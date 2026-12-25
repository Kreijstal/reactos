/*
 * PROJECT:     ReactOS NDIS library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * FILE:        drivers/network/ndis/ndis/60adapter.c
 * PURPOSE:     NDIS 6 LOGICAL_ADAPTER lifecycle.
 *
 *              Allocates a LOGICAL_ADAPTER (the same struct the legacy
 *              5.x library uses) plus a NDIS6_ADAPTER_EXT for the
 *              NDIS 6 specific state. Inserts on the global
 *              AdapterListHead so MiniLocateDevice() finds it for
 *              NdisOpenAdapter callers.
 *
 *              Calls the driver's MiniportInitializeEx with a freshly
 *              built NDIS_MINIPORT_INIT_PARAMETERS, then waits for the
 *              halt callback path to tear everything down.
 *
 *              Created on the dev-nt6-1 branch by the NDIS 5↔6 bridge
 *              work that lets e1000e move real packets.
 *
 * COPYRIGHT:   Copyright 2026 dev-nt6-1 branch contributors
 */

#include "ndis6_internal.h"
#include <ntstrsafe.h>
#include <ndisguid.h>

#define NDIS6_ADAPTER_TAG  'aDNn'  /* "nNDa" */

/* ============================================================================
 *  Ndis6ReadExportName — read "\Device\{NetCfgInstanceId}" from the
 *  device's Class\<GUID>\<Instance>\Linkage key in the registry.
 *
 *  Ported from the legacy NDIS 5 NdisIAddDevice (miniport.c:2500-2588).
 *  Having the same adapter name as the legacy path is mandatory because
 *  protocol drivers like tcpip.sys call NdisOpenAdapter with the GUID-
 *  based name they read from their own Linkage\Bind registry list, and
 *  MiniLocateDevice does an exact string compare.
 * ============================================================================ */

static NTSTATUS
Ndis6ReadExportName(
    _In_  PDEVICE_OBJECT   Pdo,
    _Out_ PUNICODE_STRING  ExportName)
{
    static const WCHAR ClassKeyName[]   = L"Class\\";
    static const WCHAR LinkageKeyName[] = L"\\Linkage";
    WCHAR* LinkageKeyBuffer;
    ULONG  DriverKeyLength = 0;
    RTL_QUERY_REGISTRY_TABLE QueryTable[2];
    NTSTATUS Status;

    RtlInitUnicodeString(ExportName, NULL);

    Status = IoGetDeviceProperty(Pdo, DevicePropertyDriverKeyName,
                                 0, NULL, &DriverKeyLength);
    if (Status != STATUS_BUFFER_TOO_SMALL &&
        Status != STATUS_BUFFER_OVERFLOW &&
        Status != STATUS_SUCCESS)
    {
        return Status;
    }

    LinkageKeyBuffer = (WCHAR*)ExAllocatePoolWithTag(
        PagedPool,
        DriverKeyLength + sizeof(ClassKeyName) + sizeof(LinkageKeyName),
        NDIS6_ADAPTER_TAG);
    if (LinkageKeyBuffer == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = IoGetDeviceProperty(
        Pdo, DevicePropertyDriverKeyName, DriverKeyLength,
        LinkageKeyBuffer + ((sizeof(ClassKeyName) - sizeof(WCHAR)) / sizeof(WCHAR)),
        &DriverKeyLength);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(LinkageKeyBuffer, NDIS6_ADAPTER_TAG);
        return Status;
    }

    /* Prefix "Class\" */
    RtlCopyMemory(LinkageKeyBuffer, ClassKeyName,
                  sizeof(ClassKeyName) - sizeof(WCHAR));
    /* Append "\Linkage" after the driver key */
    RtlCopyMemory(
        LinkageKeyBuffer + ((sizeof(ClassKeyName) - sizeof(WCHAR) +
                             DriverKeyLength - sizeof(WCHAR)) / sizeof(WCHAR)),
        LinkageKeyName, sizeof(LinkageKeyName));

    RtlZeroMemory(QueryTable, sizeof(QueryTable));
    QueryTable[0].Flags        = RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_DIRECT;
    QueryTable[0].Name         = L"Export";
    QueryTable[0].EntryContext = ExportName;

    Status = RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, LinkageKeyBuffer,
                                    QueryTable, NULL, NULL);
    ExFreePoolWithTag(LinkageKeyBuffer, NDIS6_ADAPTER_TAG);
    return Status;
}

static VOID
Ndis6FreeAdapterName(_Inout_ PUNICODE_STRING Name)
{
    if (Name->Buffer)
    {
        RtlFreeUnicodeString(Name);
        Name->Buffer = NULL;
    }
}

static HANDLE
Ndis6ImOpenKey(_In_ PCWSTR Path)
{
    UNICODE_STRING KeyPath;
    OBJECT_ATTRIBUTES Oa;
    HANDLE Key = NULL;
    ULONG Disp;

    RtlInitUnicodeString(&KeyPath, Path);
    InitializeObjectAttributes(&Oa, &KeyPath,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&Key, KEY_ALL_ACCESS, &Oa, 0, NULL,
                                REG_OPTION_NON_VOLATILE, &Disp)))
        return NULL;
    return Key;
}

static VOID
Ndis6ImSetSz(_In_ HANDLE Key, _In_ PCWSTR Name, _In_ ULONG Type, _In_ PCWSTR Value)
{
    UNICODE_STRING ValName;
    SIZE_T Chars = wcslen(Value) + 1;
    RtlInitUnicodeString(&ValName, Name);
    if (Type == REG_MULTI_SZ)
        Chars += 1;
    ZwSetValueKey(Key, &ValName, 0, Type, (PVOID)Value,
                  (ULONG)(Chars * sizeof(WCHAR)));
}

static VOID
Ndis6ImAppendBind(_In_ PCWSTR Device)
{
    HANDLE Key;
    UNICODE_STRING ValName;
    NTSTATUS Status;
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    ULONG Len = 0, NewLen, DevBytes = (ULONG)((wcslen(Device) + 1) * sizeof(WCHAR));
    PWCHAR Buf, p;

    Key = Ndis6ImOpenKey(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Linkage");
    if (Key == NULL)
        return;

    RtlInitUnicodeString(&ValName, L"Bind");
    ZwQueryValueKey(Key, &ValName, KeyValuePartialInformation, NULL, 0, &Len);

    NewLen = (Len ? Len : FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data)) + DevBytes + sizeof(WCHAR);
    Info = (PKEY_VALUE_PARTIAL_INFORMATION)ExAllocatePoolWithTag(PagedPool, NewLen, NDIS6_ADAPTER_TAG);
    if (Info == NULL) { ZwClose(Key); return; }

    Buf = (PWCHAR)Info->Data;
    if (Len)
    {
        Status = ZwQueryValueKey(Key, &ValName, KeyValuePartialInformation, Info, Len, &Len);
        if (!NT_SUCCESS(Status)) { ExFreePoolWithTag(Info, NDIS6_ADAPTER_TAG); ZwClose(Key); return; }
        for (p = Buf; *p; p += wcslen(p) + 1)
        {
            if (_wcsicmp(p, Device) == 0)
            {
                ExFreePoolWithTag(Info, NDIS6_ADAPTER_TAG);
                ZwClose(Key);
                return;
            }
        }
        RtlCopyMemory(p, Device, DevBytes);
        p[wcslen(Device) + 1] = L'\0';
        NewLen = (ULONG)(((PUCHAR)(p + wcslen(Device) + 2)) - (PUCHAR)Buf);
    }
    else
    {
        RtlCopyMemory(Buf, Device, DevBytes);
        Buf[wcslen(Device) + 1] = L'\0';
        NewLen = DevBytes + sizeof(WCHAR);
    }

    ZwSetValueKey(Key, &ValName, 0, REG_MULTI_SZ, Buf, NewLen);
    ExFreePoolWithTag(Info, NDIS6_ADAPTER_TAG);
    ZwClose(Key);
}

VOID
Ndis6ImSeedTcpipRegistry(
    _In_ PCUNICODE_STRING DeviceName,
    _In_ BOOLEAN CreateClassKey)
{
    static const WCHAR ClassBase[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Class\\{4D36E972-E325-11CE-BFC1-08002BE10318}\\";
    static const WCHAR IfBase[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\";
    static LONG InstanceSeq = 0x4000;
    WCHAR Guid[64];
    WCHAR Path[300];
    HANDLE Key;
    USHORT i, gstart = 0;
    ULONG One = 1, glen;

    for (i = (USHORT)(DeviceName->Length / sizeof(WCHAR)); i > 0; i--)
    {
        if (DeviceName->Buffer[i - 1] == L'\\') { gstart = i; break; }
    }
    glen = (DeviceName->Length / sizeof(WCHAR)) - gstart;
    if (glen == 0 || glen >= RTL_NUMBER_OF(Guid))
        return;
    RtlCopyMemory(Guid, &DeviceName->Buffer[gstart], glen * sizeof(WCHAR));
    Guid[glen] = L'\0';

    if (CreateClassKey)
    {
        RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls%04X", ClassBase,
                            InterlockedIncrement(&InstanceSeq));
        Key = Ndis6ImOpenKey(Path);
        if (Key != NULL)
        {
            Ndis6ImSetSz(Key, L"DriverDesc", REG_SZ, L"ReactOS NDIS Virtual Miniport");
            Ndis6ImSetSz(Key, L"NetCfgInstanceId", REG_SZ, Guid);
            ZwClose(Key);
        }
        RtlStringCchCatW(Path, RTL_NUMBER_OF(Path), L"\\Linkage");
        Key = Ndis6ImOpenKey(Path);
        if (Key != NULL)
        {
            Ndis6ImSetSz(Key, L"RootDevice", REG_SZ, Guid);
            Ndis6ImSetSz(Key, L"Export", REG_SZ, DeviceName->Buffer);
            Ndis6ImSetSz(Key, L"UpperBind", REG_SZ, L"Tcpip");
            ZwClose(Key);
        }
    }

    RtlStringCchPrintfW(Path, RTL_NUMBER_OF(Path), L"%ls%ls", IfBase, Guid);
    Key = Ndis6ImOpenKey(Path);
    if (Key != NULL)
    {
        UNICODE_STRING ValName;
        ULONG Length;
        NTSTATUS Status;

        /* Keep a configuration the adapter already has: a static address
         * written before the device started, or the one from the last boot */
        RtlInitUnicodeString(&ValName, L"EnableDHCP");
        Status = ZwQueryValueKey(Key, &ValName, KeyValuePartialInformation, NULL, 0, &Length);
        if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW)
        {
            ZwSetValueKey(Key, &ValName, 0, REG_DWORD, &One, sizeof(One));
            Ndis6ImSetSz(Key, L"IPAddress", REG_MULTI_SZ, L"0.0.0.0");
            Ndis6ImSetSz(Key, L"SubnetMask", REG_MULTI_SZ, L"0.0.0.0");
            Ndis6ImSetSz(Key, L"DefaultGateway", REG_MULTI_SZ, L"");
        }
        ZwClose(Key);
    }

    Ndis6ImAppendBind(DeviceName->Buffer);
    DbgPrint("NDIS6: seeded TCPIP registry for %wZ\n", DeviceName);
}

/* ============================================================================
 *  Ndis6CreateLogicalAdapter
 *
 *  Called from Ndis6AddDevice (60driver.c) when PnP enumerates a device
 *  the driver claims. Builds the LOGICAL_ADAPTER + extension and inserts
 *  on AdapterListHead. Does NOT call the driver's InitializeHandlerEx —
 *  that happens at IRP_MN_START_DEVICE time after PnP has assigned
 *  resources.
 * ============================================================================ */

NDIS_STATUS
Ndis6CreateLogicalAdapter(
    _In_  PNDIS6_DRIVER_BLOCK   DriverBlock,
    _In_  PDEVICE_OBJECT        Pdo,
    _Out_ PLOGICAL_ADAPTER*     AdapterOut)
{
    PLOGICAL_ADAPTER    Adapter;
    PNDIS6_ADAPTER_EXT  Ext;
    PDEVICE_OBJECT      Fdo;
    NTSTATUS            Status;
    UNICODE_STRING      AdapterName;
    KIRQL               OldIrql;
    extern LIST_ENTRY   AdapterListHead;
    extern KSPIN_LOCK   AdapterListLock;

    if (DriverBlock == NULL || Pdo == NULL || AdapterOut == NULL)
        return NDIS_STATUS_INVALID_PARAMETER;

    *AdapterOut = NULL;

    /* Read \Device\{NetCfgInstanceId} from the registry so protocol
     * drivers (tcpip.sys) can find us by the same GUID name they
     * stored in their own Linkage\Bind list. */
    Status = Ndis6ReadExportName(Pdo, &AdapterName);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Create an FDO whose DeviceExtension is our LOGICAL_ADAPTER.
     * The device object IS named — it's \Device\{GUID} — so that
     * ObReferenceObjectByName in the legacy NdisOpenAdapter path
     * can open it in addition to MiniLocateDevice finding it. */
    Status = IoCreateDevice(
        DriverBlock->DriverObject,
        sizeof(LOGICAL_ADAPTER),
        &AdapterName,
        FILE_DEVICE_PHYSICAL_NETCARD,
        0,
        FALSE,
        &Fdo);
    if (!NT_SUCCESS(Status))
    {
        Ndis6FreeAdapterName(&AdapterName);
        return Status;
    }

    Adapter = (PLOGICAL_ADAPTER)Fdo->DeviceExtension;
    RtlZeroMemory(Adapter, sizeof(*Adapter));

    Adapter->IsNdis6 = TRUE;

    /* Allocate the NDIS 6 extension. */
    Ext = (PNDIS6_ADAPTER_EXT)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(NDIS6_ADAPTER_EXT), NDIS6_ADAPTER_TAG);
    if (Ext == NULL)
    {
        IoDeleteDevice(Fdo);
        Ndis6FreeAdapterName(&AdapterName);
        return NDIS_STATUS_RESOURCES;
    }

    RtlZeroMemory(Ext, sizeof(*Ext));
    Ext->Adapter                = Adapter;
    Ext->DriverBlock            = DriverBlock;
    Ext->PhysicalDeviceObject   = Pdo;
    Ext->FunctionalDeviceObject = Fdo;
    KeInitializeSpinLock(&Ext->IsrLock);

    /* Phase 3 TX thunk: in-flight wrapper NBL list. */
    KeInitializeSpinLock(&Ext->TxLookupLock);
    InitializeListHead(&Ext->InFlightNblsTx);
    /* A1: drain event — notification, manually reset when a send lands on
     * the in-flight list, set when the count decrements. HaltEx waits
     * for count == 0 with a timeout. */
    Ext->TxInFlightCount = 0;
    KeInitializeEvent(&Ext->TxDrainEvent, NotificationEvent, TRUE);

    /* A4: Pause/Restart state machine — starts paused after InitializeEx
     * and transitions to running when a protocol opens the adapter. */
    Ext->PauseState    = NDIS6_PAUSE_STATE_PAUSED;
    Ext->PauseStatus   = NDIS_STATUS_SUCCESS;
    Ext->RestartStatus = NDIS_STATUS_SUCCESS;
    KeInitializeEvent(&Ext->PauseEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ext->RestartEvent, SynchronizationEvent, FALSE);

    /* Phase 3 OID thunk: legacy-NDIS5-request waiter list. */
    KeInitializeSpinLock(&Ext->OidWaiterLock);
    InitializeListHead(&Ext->OidWaiters);

    /* Phase 7B: per-adapter NDIS 6 filter module list. */
    KeInitializeSpinLock(&Ext->FilterModuleListLock);
    InitializeListHead(&Ext->FilterModuleList);

    /* Per-adapter native NDIS 6 protocol binding list. Populated by
     * NdisOpenAdapterEx, walked by the native send/receive datapath. */
    KeInitializeSpinLock(&Ext->ProtocolBindingListLock);
    InitializeListHead(&Ext->ProtocolBindingList);

    /* Phase 3 TX wrapper NBL pool — allocate using the bridge's own
     * NdisAllocateNetBufferListPool. fAllocateNetBuffer=TRUE so each NBL
     * comes with an embedded NB; we wrap the caller's MDL chain into the
     * embedded NB instead of allocating a backing data buffer. */
    {
        NET_BUFFER_LIST_POOL_PARAMETERS PoolParams;
        NdisZeroMemory(&PoolParams, sizeof(PoolParams));
        PoolParams.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
        PoolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
        PoolParams.Header.Size     = sizeof(NET_BUFFER_LIST_POOL_PARAMETERS);
        PoolParams.ProtocolId      = NDIS_PROTOCOL_ID_DEFAULT;
        PoolParams.fAllocateNetBuffer = TRUE;
        PoolParams.ContextSize     = 0;
        PoolParams.PoolTag         = 'TxNb';
        PoolParams.DataSize        = 0;
        Ext->TxWrapperNblPool = NdisAllocateNetBufferListPool(NULL, &PoolParams);
    }

    /* Phase 3 RX legacy packet/buffer pools — used to wrap incoming NBs
     * as legacy NDIS_PACKETs for tcpip's ProtocolReceivePacketHandler.
     * Sized to e1000e's typical RX batch (64 NBs per DPC budget). */
    {
        NDIS_STATUS PoolStatus;
        NdisAllocateBufferPool(&PoolStatus, &Ext->RxLegacyBufferPool, 64);
        DbgPrint("NDIS6-INIT: NdisAllocateBufferPool -> 0x%08lx, handle=%p\n",
                 (ULONG)PoolStatus, Ext->RxLegacyBufferPool);
        if (PoolStatus != NDIS_STATUS_SUCCESS)
            Ext->RxLegacyBufferPool = NULL;

        NdisAllocatePacketPool(&PoolStatus, &Ext->RxLegacyPacketPool, 64,
                               sizeof(PVOID) * 4);
        DbgPrint("NDIS6-INIT: NdisAllocatePacketPool -> 0x%08lx, handle=%p\n",
                 (ULONG)PoolStatus, Ext->RxLegacyPacketPool);
        if (PoolStatus != NDIS_STATUS_SUCCESS)
            Ext->RxLegacyPacketPool = NULL;
    }

    Adapter->Ndis6Context = Ext;
    /* The NdisMResetComplete macro calls it */
    Adapter->NdisMiniportBlock.ResetCompleteHandler = MiniResetComplete;

    /* Initialize the protocol list and the lock that legacy receive code
     * walks. The mininport_block lock is used by MiniIndicateData(). */
    InitializeListHead(&Adapter->ProtocolListHead);
    KeInitializeSpinLock(&Adapter->NdisMiniportBlock.Lock);

    /* Stash the synthesized name in the miniport block so legacy code
     * (MiniLocateDevice) can match it. */
    Adapter->NdisMiniportBlock.MiniportName = AdapterName;

    /* Populate the device-object pointers in the legacy NdisMiniportBlock
     * so the existing NdisMGetDeviceProperty implementation in
     * miniport.c:3186 returns the right values for NDIS 6 adapters. */
    Adapter->NdisMiniportBlock.PhysicalDeviceObject = Pdo;
    Adapter->NdisMiniportBlock.DeviceObject         = Fdo;
    /* BusType / BusNumber: sniff the PDO's owning driver name to pick a
     * sensible default. PCI miniports (e1000e, virtio-net 6.x, etc.) sit
     * on \Driver\PCI; USB miniports (usbrndis) sit on \Driver\USBHUB.
     * Anything else falls through to NdisInterfacePci which is the safest
     * default for the legacy NdisMMapIoSpace fallback path. */
    Adapter->NdisMiniportBlock.BusType    = NdisInterfacePci;
    Adapter->NdisMiniportBlock.BusNumber  = 0;
    if (Pdo != NULL && Pdo->DriverObject != NULL)
    {
        PUNICODE_STRING DrvName = &Pdo->DriverObject->DriverName;
        if (DrvName->Buffer != NULL && DrvName->Length >= sizeof(L"\\Driver\\USB"))
        {
            /* Case-insensitive prefix match for USBHUB / USBPORT / USB. */
            if ((DrvName->Buffer[8]  == L'U' || DrvName->Buffer[8]  == L'u') &&
                (DrvName->Buffer[9]  == L'S' || DrvName->Buffer[9]  == L's') &&
                (DrvName->Buffer[10] == L'B' || DrvName->Buffer[10] == L'b'))
            {
                Adapter->NdisMiniportBlock.BusType = NdisInterfaceUSB;
            }
        }
    }

    /* Attach to the device stack so we receive subsequent PnP IRPs.
     * Use IoAttachDeviceToDeviceStack which is the canonical pattern. */
    Adapter->NdisMiniportBlock.NextDeviceObject =
        IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (Adapter->NdisMiniportBlock.NextDeviceObject == NULL)
    {
        ExFreePoolWithTag(Ext, NDIS6_ADAPTER_TAG);
        IoDeleteDevice(Fdo);
        Ndis6FreeAdapterName(&AdapterName);
        return NDIS_STATUS_RESOURCES;
    }

    /* The network adapter interface, enabled while the miniport runs, as
     * for the miniports of the legacy path (NdisIAddDevice). */
    Status = IoRegisterDeviceInterface(Pdo, &GUID_DEVINTERFACE_NET, NULL,
                                       &Adapter->NdisMiniportBlock.SymbolicLinkName);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("NDIS6: no network interface for %wZ (0x%08lx)\n", &AdapterName, Status);
        RtlInitEmptyUnicodeString(&Adapter->NdisMiniportBlock.SymbolicLinkName, NULL, 0);
    }

    Fdo->Flags |= DO_DIRECT_IO | DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    /* Insert into the global adapter list so legacy NdisOpenAdapter
     * (which calls MiniLocateDevice) can find this adapter by name. */
    KeAcquireSpinLock(&AdapterListLock, &OldIrql);
    InsertTailList(&AdapterListHead, &Adapter->ListEntry);
    KeReleaseSpinLock(&AdapterListLock, OldIrql);

    *AdapterOut = Adapter;
    return NDIS_STATUS_SUCCESS;
}

/* ============================================================================
 *  Ndis6CallMiniportInitializeEx
 *
 *  Builds an NDIS_MINIPORT_INIT_PARAMETERS from the saved driver
 *  characteristics + the resources extracted in IRP_MN_START_DEVICE,
 *  and calls the driver's InitializeHandlerEx. The driver runs to
 *  completion and (if everything works) calls NdisMSetMiniportAttributes
 *  several times before returning, which populates Ext->RegistrationAttrs
 *  and Ext->GeneralAttrs.
 * ============================================================================ */

NDIS_STATUS
Ndis6CallMiniportInitializeEx(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    NDIS_MINIPORT_INIT_PARAMETERS  Params;
    PNDIS6_ADAPTER_EXT             Ext;
    NDIS_STATUS                    Status;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return NDIS_STATUS_INVALID_PARAMETER;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL || Ext->DriverBlock == NULL)
        return NDIS_STATUS_INVALID_PARAMETER;

    if (Ext->DriverBlock->Characteristics.InitializeHandlerEx == NULL)
        return NDIS_STATUS_BAD_CHARACTERISTICS;

    RtlZeroMemory(&Params, sizeof(Params));
    Params.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    Params.Header.Revision = NDIS_MINIPORT_INIT_PARAMETERS_REVISION_1;
    Params.Header.Size     = sizeof(Params);

    Params.Flags                     = 0;
    /* AllocatedResources is a PNDIS_RESOURCE_LIST which is really
     * PCM_PARTIAL_RESOURCE_LIST — the inner partial list, NOT the outer
     * CM_RESOURCE_LIST. Skip one level of indirection from what PnP
     * handed us. e1000e walks ResourceList->PartialDescriptors[] and
     * expects the real CmResourceTypeMemory/Port/Interrupt descriptors. */
    if (Ext->AllocatedResourcesTranslated &&
        Ext->AllocatedResourcesTranslated->Count > 0)
    {
        Params.AllocatedResources = (PNDIS_RESOURCE_LIST)
            &Ext->AllocatedResourcesTranslated->List[0].PartialResourceList;
    }
    Params.IMDeviceInstanceContext   = NULL;
    /* NetAdapterCx: the context given to NdisWdfPnPAddDevice */
    Params.MiniportAddDeviceContext  = Ext->IsNetCx ? Adapter->NdisMiniportBlock.DeviceContext : NULL;
    Params.IfIndex                   = 0;
    Params.NetLuid.Value             = 0;
    Params.DefaultPortAuthStates     = NULL;
    Params.PciDeviceCustomProperties = NULL;

    /* Call the driver. The handle we hand it is the LOGICAL_ADAPTER
     * pointer, which the driver round-trips back to us via every
     * subsequent NdisM* call. */
    DbgPrint("NDIS6: InitializeEx → driver (adapter=%p pdo=%p fdo=%p next=%p)\n", Adapter, Adapter->NdisMiniportBlock.PhysicalDeviceObject, Adapter->NdisMiniportBlock.DeviceObject, Adapter->NdisMiniportBlock.NextDeviceObject);
    Status = Ext->DriverBlock->Characteristics.InitializeHandlerEx(
        (NDIS_HANDLE)Adapter,
        Ext->DriverBlock->MiniportDriverContext,
        &Params);
    DbgPrint("NDIS6: InitializeEx returned 0x%08lx (ctx=%p)\n", (ULONG)Status, Ext->MiniportAdapterContext);

    return Status;
}

/* ============================================================================
 *  Ndis6CallMiniportHaltEx — symmetric tear-down
 * ============================================================================ */

VOID
Ndis6CallMiniportHaltEx(
    _In_ PLOGICAL_ADAPTER Adapter,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PNDIS6_ADAPTER_EXT Ext;
    LARGE_INTEGER      Timeout;
    NTSTATUS           WaitStatus;
    LONG               StartingCount;
    LONG               RemainingCount;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL || Ext->DriverBlock == NULL)
        return;

    /* A4: Pause the driver first so it stops accepting new sends. This
     * gives the TX DPC a chance to drain what's already in flight and
     * prevents new NBLs from landing on InFlightNblsTx while we wait. */
    (VOID)Ndis6CallMiniportPauseEx(Adapter);

    /* A1: drain in-flight TX wrapper NBLs before the driver tears down.
     * NdisMSendNetBufferListsComplete (60thunk_tx.c) decrements
     * TxInFlightCount and signals TxDrainEvent when it hits zero. We
     * wait up to 5 seconds for the count to drain, then push through
     * regardless — an NBL leak is preferable to hanging REMOVE_DEVICE.
     *
     * The common case is count == 0 because the stack has already
     * stopped sending by the time PnP sends REMOVE; we just sample
     * the event and return immediately. The wait only blocks when a
     * send is genuinely in flight on the miniport's TX DPC. */
    StartingCount = Ext->TxInFlightCount;
    if (StartingCount > 0)
    {
        DbgPrint("NDIS6: HaltEx draining %ld in-flight TX NBLs\n", StartingCount);

        /* Clear the event so we wait for the NEXT decrement. We own
         * the event setter side (TerminalSendComplete), so clearing
         * here can't race the setter in a problematic way — if the
         * count is about to hit zero we'll see it in the re-sample
         * after the wait. */
        KeClearEvent(&Ext->TxDrainEvent);

        /* If the count was already zero when the setter side raced
         * our clear, the sampling after the clear catches it. */
        if (Ext->TxInFlightCount == 0)
        {
            KeSetEvent(&Ext->TxDrainEvent, IO_NO_INCREMENT, FALSE);
        }
        else
        {
            /* 5-second absolute timeout (negative = relative 100-ns units). */
            Timeout.QuadPart = -50000000LL;
            WaitStatus = KeWaitForSingleObject(&Ext->TxDrainEvent,
                                               Executive, KernelMode,
                                               FALSE, &Timeout);
            RemainingCount = Ext->TxInFlightCount;
            if (WaitStatus == STATUS_TIMEOUT && RemainingCount > 0)
            {
                DbgPrint("NDIS6: HaltEx drain TIMEOUT, %ld NBLs still in flight — leaking\n",
                         RemainingCount);
                /* Fall through. The send-completion path will still
                 * try to call MiniSendComplete on an adapter whose
                 * extension may be gone. Ndis6FilterTerminalSendComplete
                 * checks for NULL Ext and drops the call, so this just
                 * leaks the wrapper NBL and the legacy protocol's
                 * SendCompleteHandler never fires for those packets. */
            }
        }
    }

    if (Ext->DriverBlock->Characteristics.HaltHandlerEx != NULL &&
        Ext->MiniportAdapterContext != NULL)
    {
        Ext->DriverBlock->Characteristics.HaltHandlerEx(
            Ext->MiniportAdapterContext, HaltAction);
        Ext->MiniportAdapterContext = NULL;
    }
}

/* ============================================================================
 *  A4: Pause/Restart state machine
 *
 *  NDIS 6 miniports transition through running → pausing → paused →
 *  restarting → running. Pause stops the driver's send/receive; Restart
 *  wakes them back up. We call Pause before filter attach/detach and
 *  before Halt; Restart after attach and after init. Drivers may return
 *  PENDING from PauseHandler/RestartHandler and call NdisMPauseComplete /
 *  NdisMRestartComplete when the transition is done; we wait on the
 *  respective event in that case.
 * ============================================================================ */

NDIS_STATUS
Ndis6CallMiniportPauseEx(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    PNDIS6_ADAPTER_EXT           Ext;
    NDIS_MINIPORT_PAUSE_PARAMETERS PauseParams;
    NDIS_STATUS                  Status;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return NDIS_STATUS_INVALID_PARAMETER;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL || Ext->DriverBlock == NULL ||
        Ext->DriverBlock->Characteristics.PauseHandler == NULL ||
        Ext->MiniportAdapterContext == NULL)
    {
        /* Driver has no pause handler — treat as already paused. Many
         * simple miniports don't need pause semantics and fall through. */
        Ext->PauseState = NDIS6_PAUSE_STATE_PAUSED;
        return NDIS_STATUS_SUCCESS;
    }

    if (Ext->PauseState == NDIS6_PAUSE_STATE_PAUSED ||
        Ext->PauseState == NDIS6_PAUSE_STATE_PAUSING)
    {
        return NDIS_STATUS_SUCCESS;
    }

    RtlZeroMemory(&PauseParams, sizeof(PauseParams));
    PauseParams.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    PauseParams.Header.Revision = NDIS_MINIPORT_PAUSE_PARAMETERS_REVISION_1;
    PauseParams.Header.Size     = sizeof(PauseParams);
    PauseParams.Flags           = 0;
    PauseParams.PauseReason     = 0;

    Ext->PauseState  = NDIS6_PAUSE_STATE_PAUSING;
    Ext->PauseStatus = NDIS_STATUS_PENDING;
    KeClearEvent(&Ext->PauseEvent);

    DbgPrint("NDIS6: Pause → driver\n");
    Status = Ext->DriverBlock->Characteristics.PauseHandler(
        Ext->MiniportAdapterContext, &PauseParams);
    DbgPrint("NDIS6: PauseHandler returned 0x%08lx\n", (ULONG)Status);

    if (Status == NDIS_STATUS_PENDING)
    {
        LARGE_INTEGER Timeout;
        Timeout.QuadPart = -50000000LL;  /* 5 seconds */
        KeWaitForSingleObject(&Ext->PauseEvent, Executive, KernelMode,
                              FALSE, &Timeout);
        Status = Ext->PauseStatus;
    }

    if (NT_SUCCESS(Status))
        Ext->PauseState = NDIS6_PAUSE_STATE_PAUSED;
    else
        Ext->PauseState = NDIS6_PAUSE_STATE_RUNNING;  /* stay in running on fail */

    return Status;
}

NDIS_STATUS
Ndis6CallMiniportRestartEx(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    PNDIS6_ADAPTER_EXT                 Ext;
    NDIS_MINIPORT_RESTART_PARAMETERS   RestartParams;
    NDIS_STATUS                        Status;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return NDIS_STATUS_INVALID_PARAMETER;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL || Ext->DriverBlock == NULL ||
        Ext->DriverBlock->Characteristics.RestartHandler == NULL ||
        Ext->MiniportAdapterContext == NULL)
    {
        Ext->PauseState = NDIS6_PAUSE_STATE_RUNNING;
        return NDIS_STATUS_SUCCESS;
    }

    if (Ext->PauseState == NDIS6_PAUSE_STATE_RUNNING ||
        Ext->PauseState == NDIS6_PAUSE_STATE_RESTARTING)
    {
        return NDIS_STATUS_SUCCESS;
    }

    RtlZeroMemory(&RestartParams, sizeof(RestartParams));
    RestartParams.Header.Type     = NDIS_OBJECT_TYPE_DEFAULT;
    RestartParams.Header.Revision = NDIS_MINIPORT_RESTART_PARAMETERS_REVISION_1;
    RestartParams.Header.Size     = sizeof(RestartParams);
    RestartParams.RestartAttributes = NULL;
    RestartParams.Flags             = 0;

    Ext->PauseState    = NDIS6_PAUSE_STATE_RESTARTING;
    Ext->RestartStatus = NDIS_STATUS_PENDING;
    KeClearEvent(&Ext->RestartEvent);

    DbgPrint("NDIS6: Restart → driver\n");
    Status = Ext->DriverBlock->Characteristics.RestartHandler(
        Ext->MiniportAdapterContext, &RestartParams);
    DbgPrint("NDIS6: RestartHandler returned 0x%08lx\n", (ULONG)Status);

    if (Status == NDIS_STATUS_PENDING)
    {
        LARGE_INTEGER Timeout;
        Timeout.QuadPart = -50000000LL;  /* 5 seconds */
        KeWaitForSingleObject(&Ext->RestartEvent, Executive, KernelMode,
                              FALSE, &Timeout);
        Status = Ext->RestartStatus;
    }

    if (NT_SUCCESS(Status))
        Ext->PauseState = NDIS6_PAUSE_STATE_RUNNING;
    else
        Ext->PauseState = NDIS6_PAUSE_STATE_PAUSED;  /* stay paused on fail */

    return Status;
}

/* ============================================================================
 *  NdisMPauseComplete / NdisMRestartComplete — driver-side callbacks
 *
 *  A driver returning PENDING from its PauseHandler or RestartHandler must
 *  call these when the transition finishes. We record the status and set
 *  the event the wait-side is blocked on.
 * ============================================================================ */

VOID
NTAPI
NdisMPauseComplete(
    _In_ NDIS_HANDLE NdisMiniportHandle)
{
    PLOGICAL_ADAPTER    Adapter = (PLOGICAL_ADAPTER)NdisMiniportHandle;
    PNDIS6_ADAPTER_EXT  Ext;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL)
        return;

    Ext->PauseStatus = NDIS_STATUS_SUCCESS;
    KeSetEvent(&Ext->PauseEvent, IO_NO_INCREMENT, FALSE);
}

VOID
NTAPI
NdisMRestartComplete(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ NDIS_STATUS Status)
{
    PLOGICAL_ADAPTER    Adapter = (PLOGICAL_ADAPTER)NdisMiniportHandle;
    PNDIS6_ADAPTER_EXT  Ext;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return;

    Ext = NDIS6_EXT(Adapter);
    if (Ext == NULL)
        return;

    Ext->RestartStatus = Status;
    KeSetEvent(&Ext->RestartEvent, IO_NO_INCREMENT, FALSE);
}

/* ============================================================================
 *  Ndis6UnbindProtocolsFromAdapter — unbind every protocol before removal
 * ============================================================================ */

static
BOOLEAN
Ndis6ListContains(
    _In_ PLIST_ENTRY ListHead,
    _In_ PLIST_ENTRY Entry)
{
    PLIST_ENTRY Current;

    for (Current = ListHead->Flink; Current != ListHead; Current = Current->Flink)
    {
        if (Current == Entry)
            return TRUE;
    }
    return FALSE;
}

/*
 * Waits for a protocol to close its binding (NdisCloseAdapter[Ex]) after its
 * unbind handler pended or returned. Only compares list entries: the protocol
 * may have freed the binding. Returns FALSE if the protocol does not close it.
 */
static
BOOLEAN
Ndis6WaitForBindingClose(
    _In_ PLIST_ENTRY ListHead,
    _In_ PKSPIN_LOCK Lock,
    _In_ PLIST_ENTRY Entry)
{
    LARGE_INTEGER Delay;
    BOOLEAN Linked;
    KIRQL OldIrql;
    ULONG i;

    Delay.QuadPart = -10 * 1000 * 10; /* 10 ms */
    for (i = 0; i < 500; i++)
    {
        KeAcquireSpinLock(Lock, &OldIrql);
        Linked = Ndis6ListContains(ListHead, Entry);
        KeReleaseSpinLock(Lock, OldIrql);
        if (!Linked)
            return TRUE;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }

    DbgPrint("NDIS6: a protocol did not close its binding %p, dropping it\n", Entry);
    return FALSE;
}

/*
 * The adapter is going away: let every bound protocol unbind from it, so
 * that none of them keeps a binding to a freed adapter.
 */
VOID
Ndis6UnbindProtocolsFromAdapter(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    PNDIS6_ADAPTER_EXT Ext;
    PLIST_ENTRY Entry;
    NDIS_STATUS Status;
    KIRQL OldIrql;

    PAGED_CODE();

    if (Adapter == NULL)
        return;

    /* NDIS 6 protocols (NdisOpenAdapterEx) */
    Ext = Adapter->IsNdis6 ? NDIS6_EXT(Adapter) : NULL;
    if (Ext != NULL)
    {
        /* No protocol is offered this adapter any more */
        Ndis6LockBindings();
        Ext->Bindable = FALSE;
        Ndis6UnlockBindings();
    }
    while (Ext != NULL)
    {
        PNDIS6_PROTOCOL_BINDING Binding = NULL;
        PROTOCOL_UNBIND_ADAPTER_EX_HANDLER Unbind = NULL;
        NDIS_HANDLE BindingContext = NULL;

        KeAcquireSpinLock(&Ext->ProtocolBindingListLock, &OldIrql);
        Entry = IsListEmpty(&Ext->ProtocolBindingList) ? NULL : Ext->ProtocolBindingList.Flink;
        if (Entry != NULL)
        {
            /* One that NdisDeregisterProtocolDriver unbinds already is only waited for */
            Binding = CONTAINING_RECORD(Entry, NDIS6_PROTOCOL_BINDING, AdapterLink);
            if (InterlockedExchange(&Binding->Unbinding, TRUE) == FALSE)
            {
                Unbind = Binding->DriverBlock->Characteristics.UnbindAdapterHandlerEx;
                BindingContext = Binding->ProtocolBindingContext;
            }
        }
        KeReleaseSpinLock(&Ext->ProtocolBindingListLock, OldIrql);
        if (Entry == NULL)
            break;

        if (Unbind != NULL)
            Unbind((NDIS_HANDLE)Binding, BindingContext);

        if (!Ndis6WaitForBindingClose(&Ext->ProtocolBindingList, &Ext->ProtocolBindingListLock, Entry))
        {
            KeAcquireSpinLock(&Ext->ProtocolBindingListLock, &OldIrql);
            if (Ndis6ListContains(&Ext->ProtocolBindingList, Entry))
            {
                RemoveEntryList(Entry);
                InitializeListHead(Entry);
            }
            KeReleaseSpinLock(&Ext->ProtocolBindingListLock, OldIrql);
        }
    }

    /* NDIS 5 protocols (NdisOpenAdapter) */
    for (;;)
    {
        PADAPTER_BINDING Binding = NULL;
        UNBIND_HANDLER Unbind = NULL;

        KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
        Entry = IsListEmpty(&Adapter->ProtocolListHead) ? NULL : Adapter->ProtocolListHead.Flink;
        if (Entry != NULL)
        {
            /* One that its protocol closes already is only waited for */
            Binding = CONTAINING_RECORD(Entry, ADAPTER_BINDING, AdapterListEntry);
            if (!Binding->Closing)
                Unbind = Binding->ProtocolBinding->Chars.UnbindAdapterHandler;
        }
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        if (Entry == NULL)
            break;

        if (Unbind != NULL)
        {
            Status = NDIS_STATUS_SUCCESS;
            Unbind(&Status, Binding->NdisOpenBlock.ProtocolBindingContext, (NDIS_HANDLE)Binding);
        }

        /* It leaves the list only when no handler of the protocol runs */
        while (!Ndis6WaitForBindingClose(&Adapter->ProtocolListHead, &Adapter->NdisMiniportBlock.Lock, Entry))
            ProAbandonBinding(Adapter, Entry);
    }

    /* The check of a binding that was closing (ProCloseDpc) uses the adapter */
    KeFlushQueuedDpcs();
}

/* ============================================================================
 *  Ndis6DestroyLogicalAdapter — full tear-down (called from REMOVE_DEVICE)
 * ============================================================================ */

VOID
Ndis6DestroyLogicalAdapter(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    PNDIS6_ADAPTER_EXT Ext;
    PDEVICE_OBJECT     Fdo;
    KIRQL              OldIrql;
    extern LIST_ENTRY  AdapterListHead;
    extern KSPIN_LOCK  AdapterListLock;

    if (Adapter == NULL)
        return;

    Ext = NDIS6_EXT(Adapter);
    Fdo = Ext ? Ext->FunctionalDeviceObject : NULL;

    /* No protocol may keep a binding to the adapter we free */
    Ndis6UnbindProtocolsFromAdapter(Adapter);

    /* Phase 7B: detach any NDIS 6 filter modules attached to this adapter
     * BEFORE we tear anything else down — filters may try to issue OID
     * requests during DetachHandler and need the adapter still wired. */
    {
        extern VOID Ndis6DetachFiltersFromAdapter(PLOGICAL_ADAPTER);
        Ndis6DetachFiltersFromAdapter(Adapter);
    }

    /* Detach from the device stack BEFORE we free anything. */
    if (Adapter->NdisMiniportBlock.NextDeviceObject)
    {
        IoDetachDevice(Adapter->NdisMiniportBlock.NextDeviceObject);
        Adapter->NdisMiniportBlock.NextDeviceObject = NULL;
    }

    /* Remove from the global adapter list so no new bind requests
     * can find this adapter. */
    Ndis6LockBindings();
    KeAcquireSpinLock(&AdapterListLock, &OldIrql);
    if (Adapter->ListEntry.Flink && Adapter->ListEntry.Blink &&
        Adapter->ListEntry.Flink != &Adapter->ListEntry)
    {
        RemoveEntryList(&Adapter->ListEntry);
        Adapter->ListEntry.Flink = NULL;
        Adapter->ListEntry.Blink = NULL;
    }
    KeReleaseSpinLock(&AdapterListLock, OldIrql);
    Ndis6UnlockBindings();

    /* Free DMA, interrupt, and other resources we may have set up
     * during MiniportInitializeEx. */
    if (Ext)
    {
        Ndis6IoFreeDmaAdapter(Ext);
        Ndis6IoDisconnectInterrupt(Ext);

        /* Phase 3 thunk pools. */
        if (Ext->TxWrapperNblPool)
        {
            NdisFreeNetBufferListPool(Ext->TxWrapperNblPool);
            Ext->TxWrapperNblPool = NULL;
        }
        if (Ext->RxLegacyPacketPool)
        {
            NdisFreePacketPool(Ext->RxLegacyPacketPool);
            Ext->RxLegacyPacketPool = NULL;
        }
        if (Ext->RxLegacyBufferPool)
        {
            NdisFreeBufferPool(Ext->RxLegacyBufferPool);
            Ext->RxLegacyBufferPool = NULL;
        }
    }

    Ndis6FreeAdapterName(&Adapter->NdisMiniportBlock.MiniportName);
    if (Adapter->NdisMiniportBlock.SymbolicLinkName.Buffer != NULL)
    {
        IoSetDeviceInterfaceState(&Adapter->NdisMiniportBlock.SymbolicLinkName, FALSE);
        RtlFreeUnicodeString(&Adapter->NdisMiniportBlock.SymbolicLinkName);
    }

    /* Sever the LOGICAL_ADAPTER → Ext link before freeing Ext, so any
     * stale reference goes through a NULL check rather than touching
     * freed memory. */
    Adapter->Ndis6Context = NULL;
    Adapter->IsNdis6 = FALSE;

    if (Ext)
        ExFreePoolWithTag(Ext, NDIS6_ADAPTER_TAG);

    /* Finally delete the FDO. After this Adapter (which lives inside
     * Fdo->DeviceExtension) is gone — do NOT touch it again. */
    if (Fdo)
        IoDeleteDevice(Fdo);
}

/* ============================================================================
 *  Ndis6AllocateAdapterExt — NDIS 6 extension of an adapter instance that
 *  is not a plain PnP FDO (IM upper miniport, NetAdapterCx adapter).
 * ============================================================================ */
static PNDIS6_ADAPTER_EXT
Ndis6AllocateAdapterExt(
    _In_ PLOGICAL_ADAPTER    Adapter,
    _In_ PNDIS6_DRIVER_BLOCK DriverBlock,
    _In_ PDEVICE_OBJECT      Pdo,
    _In_ PDEVICE_OBJECT      Fdo)
{
    PNDIS6_ADAPTER_EXT Ext;

    Ext = (PNDIS6_ADAPTER_EXT)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(NDIS6_ADAPTER_EXT), NDIS6_ADAPTER_TAG);
    if (Ext == NULL)
        return NULL;

    RtlZeroMemory(Ext, sizeof(*Ext));
    Ext->Adapter                = Adapter;
    Ext->DriverBlock            = DriverBlock;
    Ext->PhysicalDeviceObject   = Pdo;
    Ext->FunctionalDeviceObject = Fdo;
    KeInitializeSpinLock(&Ext->IsrLock);
    KeInitializeSpinLock(&Ext->TxLookupLock);
    InitializeListHead(&Ext->InFlightNblsTx);
    Ext->TxInFlightCount = 0;
    KeInitializeEvent(&Ext->TxDrainEvent, NotificationEvent, TRUE);
    Ext->PauseState    = NDIS6_PAUSE_STATE_PAUSED;
    Ext->PauseStatus   = NDIS_STATUS_SUCCESS;
    Ext->RestartStatus = NDIS_STATUS_SUCCESS;
    KeInitializeEvent(&Ext->PauseEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ext->RestartEvent, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&Ext->OidWaiterLock);
    InitializeListHead(&Ext->OidWaiters);
    KeInitializeSpinLock(&Ext->FilterModuleListLock);
    InitializeListHead(&Ext->FilterModuleList);
    KeInitializeSpinLock(&Ext->ProtocolBindingListLock);
    InitializeListHead(&Ext->ProtocolBindingList);

    {
        NET_BUFFER_LIST_POOL_PARAMETERS PoolParams;
        NdisZeroMemory(&PoolParams, sizeof(PoolParams));
        PoolParams.Header.Type        = NDIS_OBJECT_TYPE_DEFAULT;
        PoolParams.Header.Revision    = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
        PoolParams.Header.Size        = sizeof(NET_BUFFER_LIST_POOL_PARAMETERS);
        PoolParams.ProtocolId         = NDIS_PROTOCOL_ID_DEFAULT;
        PoolParams.fAllocateNetBuffer = TRUE;
        PoolParams.ContextSize        = 0;
        PoolParams.PoolTag            = 'TxNb';
        PoolParams.DataSize           = 0;
        Ext->TxWrapperNblPool = NdisAllocateNetBufferListPool(NULL, &PoolParams);
    }
    {
        NDIS_STATUS PoolStatus;
        NdisAllocateBufferPool(&PoolStatus, &Ext->RxLegacyBufferPool, 64);
        if (PoolStatus != NDIS_STATUS_SUCCESS)
            Ext->RxLegacyBufferPool = NULL;
        NdisAllocatePacketPool(&PoolStatus, &Ext->RxLegacyPacketPool, 64,
                               sizeof(PVOID) * 4);
        if (PoolStatus != NDIS_STATUS_SUCCESS)
            Ext->RxLegacyPacketPool = NULL;
    }

    return Ext;
}

/* ============================================================================
 *  Ndis6CreateImInstance
 *
 *  Like Ndis6CreateLogicalAdapter, but for an intermediate driver's upper
 *  (virtual) miniport: there is no PnP PDO and no lower device stack. The
 *  FDO doubles as its own "PDO" so NdisAllocateIoWorkItem and
 *  NdisMGetDeviceProperty keep working.
 * ============================================================================ */
NDIS_STATUS
Ndis6CreateImInstance(
    _In_  PNDIS6_DRIVER_BLOCK DriverBlock,
    _In_  PCUNICODE_STRING    DeviceName,
    _In_  NDIS_HANDLE         DeviceContext,
    _Out_ PLOGICAL_ADAPTER*   AdapterOut,
    _Out_ PBOOLEAN            SharesLowerName)
{
    PLOGICAL_ADAPTER    Adapter;
    PNDIS6_ADAPTER_EXT  Ext;
    PDEVICE_OBJECT      Fdo;
    NTSTATUS            Status;
    UNICODE_STRING      AdapterName;
    KIRQL               OldIrql;
    extern LIST_ENTRY   AdapterListHead;
    extern KSPIN_LOCK   AdapterListLock;

    if (DriverBlock == NULL || DeviceName == NULL || DeviceName->Buffer == NULL ||
        AdapterOut == NULL)
        return NDIS_STATUS_INVALID_PARAMETER;

    *AdapterOut = NULL;
    *SharesLowerName = FALSE;

    /* Duplicate the supplied (NUL-terminated) device name for the FDO. */
    if (!RtlCreateUnicodeString(&AdapterName, DeviceName->Buffer))
        return NDIS_STATUS_RESOURCES;

    Status = IoCreateDevice(DriverBlock->DriverObject, sizeof(LOGICAL_ADAPTER),
                            &AdapterName, FILE_DEVICE_PHYSICAL_NETCARD, 0, FALSE,
                            &Fdo);
    if (Status == STATUS_OBJECT_NAME_COLLISION && MiniLocateDevice(&AdapterName) != NULL)
    {
        /* The instance takes over the name of the adapter below it: nwifi
         * presents a native 802.11 miniport to protocols as 802.3 under the
         * miniport's own NetCfgInstanceId, as the Native Wi-Fi filter does on
         * Windows, so the interface keeps the adapter's identity (connection
         * name, Tcpip interface key).  The device object name stays with the
         * adapter below; MiniLocateDevice prefers this instance by medium. */
        Status = IoCreateDevice(DriverBlock->DriverObject, sizeof(LOGICAL_ADAPTER),
                                NULL, FILE_DEVICE_PHYSICAL_NETCARD, 0, FALSE,
                                &Fdo);
        if (NT_SUCCESS(Status))
            *SharesLowerName = TRUE;
    }
    if (!NT_SUCCESS(Status))
    {
        Ndis6FreeAdapterName(&AdapterName);
        return Status;
    }

    Adapter = (PLOGICAL_ADAPTER)Fdo->DeviceExtension;
    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->IsNdis6 = TRUE;

    /* The FDO doubles as the PDO: there is no bus underneath */
    Ext = Ndis6AllocateAdapterExt(Adapter, DriverBlock, Fdo, Fdo);
    if (Ext == NULL)
    {
        IoDeleteDevice(Fdo);
        Ndis6FreeAdapterName(&AdapterName);
        return NDIS_STATUS_RESOURCES;
    }

    Adapter->Ndis6Context = Ext;
    /* The NdisMResetComplete macro calls it */
    Adapter->NdisMiniportBlock.ResetCompleteHandler = MiniResetComplete;
    InitializeListHead(&Adapter->ProtocolListHead);
    KeInitializeSpinLock(&Adapter->NdisMiniportBlock.Lock);
    Adapter->NdisMiniportBlock.MiniportName          = AdapterName;
    Adapter->NdisMiniportBlock.PhysicalDeviceObject  = Fdo;
    Adapter->NdisMiniportBlock.DeviceObject          = Fdo;
    Adapter->NdisMiniportBlock.BusType               = NdisInterfaceInternal;
    Adapter->NdisMiniportBlock.BusNumber             = 0;
    /* The driver-private context recovered via NdisIMGetDeviceContext inside
     * the miniport's InitializeHandlerEx. */
    Adapter->NdisMiniportBlock.DeviceContext         = DeviceContext;
    /* No lower device stack to forward PnP/Power IRPs to. */
    Adapter->NdisMiniportBlock.NextDeviceObject      = NULL;

    Fdo->Flags |= DO_DIRECT_IO | DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    KeAcquireSpinLock(&AdapterListLock, &OldIrql);
    InsertTailList(&AdapterListHead, &Adapter->ListEntry);
    KeReleaseSpinLock(&AdapterListLock, OldIrql);

    *AdapterOut = Adapter;
    return NDIS_STATUS_SUCCESS;
}

/* ============================================================================
 *  Ndis6DeInitializeImDeviceInstance
 *
 *  The worker behind NdisIMDeInitializeDeviceInstance: undo
 *  Ndis6InitializeImDeviceInstance the way REMOVE_DEVICE undoes a PnP start.
 *  The protocols bound to the upper miniport unbind while it still runs, then
 *  it is paused and halted (NdisHaltDeviceInstanceDeInitialized), and the
 *  instance and its device object are destroyed, which frees its name for the
 *  next NdisIMInitializeDeviceInstanceEx.
 * ============================================================================ */
NDIS_STATUS
Ndis6DeInitializeImDeviceInstance(
    _In_ PLOGICAL_ADAPTER Adapter)
{
    PNDIS6_ADAPTER_EXT Ext;

    if (Adapter == NULL || !Adapter->IsNdis6)
        return NDIS_STATUS_FAILURE;

    Ext = NDIS6_EXT(Adapter);
    /* Only an instance Ndis6CreateImInstance made: no bus below, the device
     * object standing in for its own PDO. */
    if (Ext == NULL || Ext->IsNetCx ||
        Ext->PhysicalDeviceObject != Ext->FunctionalDeviceObject ||
        Adapter->NdisMiniportBlock.NextDeviceObject != NULL)
    {
        return NDIS_STATUS_FAILURE;
    }

    Ndis6UnbindProtocolsFromAdapter(Adapter);

    if (Ext->Initialized)
    {
        Ndis6CallMiniportHaltEx(Adapter, NdisHaltDeviceInstanceDeInitialized);
        Ext->Initialized = FALSE;
    }

    Ndis6DestroyLogicalAdapter(Adapter);
    return NDIS_STATUS_SUCCESS;
}

/* ============================================================================
 *  Ndis6CreateNetCxAdapter
 *
 *  NDIS side of a NetAdapterCx adapter (see ndiswdf.h). The client's
 *  WDFDEVICE is the FDO of the PnP stack and keeps every IRP, so the
 *  LOGICAL_ADAPTER lives in a separate named device object, \Device\{guid},
 *  owned by OwnerDriverObject (NDIS itself) and not attached to the stack.
 *  The PnP physical device object is still recorded so the adapter's
 *  registry keys (NdisOpenConfigurationEx) and properties resolve.
 * ============================================================================ */
static NTSTATUS
Ndis6MakeNetCxAdapterName(
    _Out_ PUNICODE_STRING AdapterName)
{
    UNICODE_STRING GuidString;
    GUID Guid;
    NTSTATUS Status;

    RtlInitUnicodeString(AdapterName, NULL);

    Status = ExUuidCreate(&Guid);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = RtlStringFromGUID(&Guid, &GuidString);
    if (!NT_SUCCESS(Status))
        return Status;

    AdapterName->MaximumLength = (USHORT)(sizeof(L"\\Device\\") + GuidString.Length);
    AdapterName->Buffer = ExAllocatePoolWithTag(PagedPool, AdapterName->MaximumLength, NDIS6_ADAPTER_TAG);
    if (AdapterName->Buffer == NULL)
    {
        RtlFreeUnicodeString(&GuidString);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlStringCbPrintfW(AdapterName->Buffer, AdapterName->MaximumLength,
                       L"\\Device\\%wZ", &GuidString);
    AdapterName->Length = (USHORT)(AdapterName->MaximumLength - sizeof(WCHAR));
    RtlFreeUnicodeString(&GuidString);
    return STATUS_SUCCESS;
}

NDIS_STATUS
Ndis6CreateNetCxAdapter(
    _In_  PNDIS6_DRIVER_BLOCK DriverBlock,
    _In_  PDRIVER_OBJECT      OwnerDriverObject,
    _In_  PDEVICE_OBJECT      Pdo,
    _In_  PDEVICE_OBJECT      WdfDeviceObject,
    _In_  NDIS_HANDLE         AddDeviceContext,
    _Out_ PLOGICAL_ADAPTER*   AdapterOut)
{
    PLOGICAL_ADAPTER    Adapter;
    PNDIS6_ADAPTER_EXT  Ext;
    PDEVICE_OBJECT      DeviceObject;
    UNICODE_STRING      AdapterName;
    UNICODE_STRING      ExportName;
    NTSTATUS            Status;
    KIRQL               OldIrql;
    extern LIST_ENTRY   AdapterListHead;
    extern KSPIN_LOCK   AdapterListLock;

    if (DriverBlock == NULL || OwnerDriverObject == NULL || Pdo == NULL ||
        AdapterOut == NULL)
    {
        return NDIS_STATUS_INVALID_PARAMETER;
    }

    *AdapterOut = NULL;

    /* The name protocols bind by: Linkage\Export of the device's class key
     * when the network class installer wrote one, else a fresh GUID. */
    Status = Ndis6ReadExportName(Pdo, &ExportName);
    if (NT_SUCCESS(Status))
    {
        /* RtlQueryRegistryValues allocated it; keep our own pool copy so
         * Ndis6FreeAdapterName can treat both cases alike. */
        if (!RtlCreateUnicodeString(&AdapterName, ExportName.Buffer))
            Status = STATUS_INSUFFICIENT_RESOURCES;
        RtlFreeUnicodeString(&ExportName);
    }
    else
    {
        Status = Ndis6MakeNetCxAdapterName(&ExportName);
        if (NT_SUCCESS(Status))
        {
            if (!RtlCreateUnicodeString(&AdapterName, ExportName.Buffer))
                Status = STATUS_INSUFFICIENT_RESOURCES;
            ExFreePoolWithTag(ExportName.Buffer, NDIS6_ADAPTER_TAG);
        }
    }
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IoCreateDevice(OwnerDriverObject, sizeof(LOGICAL_ADAPTER), &AdapterName,
                            FILE_DEVICE_PHYSICAL_NETCARD, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint("NDIS6: NetAdapterCx adapter device %wZ failed 0x%08lx\n", &AdapterName, Status);
        Ndis6FreeAdapterName(&AdapterName);
        return Status;
    }

    Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
    RtlZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->IsNdis6 = TRUE;

    Ext = Ndis6AllocateAdapterExt(Adapter, DriverBlock, Pdo, DeviceObject);
    if (Ext == NULL)
    {
        IoDeleteDevice(DeviceObject);
        Ndis6FreeAdapterName(&AdapterName);
        return NDIS_STATUS_RESOURCES;
    }
    Ext->IsNetCx         = TRUE;
    Ext->WdfDeviceObject = WdfDeviceObject;

    Adapter->Ndis6Context = Ext;
    /* The NdisMResetComplete macro calls it */
    Adapter->NdisMiniportBlock.ResetCompleteHandler = MiniResetComplete;
    InitializeListHead(&Adapter->ProtocolListHead);
    KeInitializeSpinLock(&Adapter->NdisMiniportBlock.Lock);
    Adapter->NdisMiniportBlock.MiniportName          = AdapterName;
    Adapter->NdisMiniportBlock.PhysicalDeviceObject  = Pdo;
    Adapter->NdisMiniportBlock.DeviceObject          = DeviceObject;
    Adapter->NdisMiniportBlock.BusType               = NdisInterfaceInternal;
    Adapter->NdisMiniportBlock.BusNumber             = 0;
    /* Handed to MiniportInitializeEx as MiniportAddDeviceContext */
    Adapter->NdisMiniportBlock.DeviceContext         = AddDeviceContext;
    /* The client's WDFDEVICE owns the stack: nothing to forward to */
    Adapter->NdisMiniportBlock.NextDeviceObject      = NULL;

    DeviceObject->Flags |= DO_DIRECT_IO | DO_POWER_PAGABLE;
    DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    KeAcquireSpinLock(&AdapterListLock, &OldIrql);
    InsertTailList(&AdapterListHead, &Adapter->ListEntry);
    KeReleaseSpinLock(&AdapterListLock, OldIrql);

    DbgPrint("NDIS6: NetAdapterCx adapter %wZ (adapter %p, pdo %p, wdf fdo %p)\n",
             &AdapterName, Adapter, Pdo, WdfDeviceObject);

    *AdapterOut = Adapter;
    return NDIS_STATUS_SUCCESS;
}

/* ============================================================================
 *  Ndis6InitializeImDeviceInstance
 *
 *  The worker behind NdisIMInitializeDeviceInstanceEx: create the IM upper
 *  miniport instance, run the driver's InitializeHandlerEx, and (on success)
 *  fan out a bind notification to the registered protocols — the same sequence
 *  the PnP START path performs for a normal miniport.
 * ============================================================================ */
NDIS_STATUS
Ndis6InitializeImDeviceInstance(
    _In_ PNDIS6_DRIVER_BLOCK DriverBlock,
    _In_ PCUNICODE_STRING    DeviceName,
    _In_ NDIS_HANDLE         DeviceContext)
{
    PLOGICAL_ADAPTER   Adapter = NULL;
    PNDIS6_ADAPTER_EXT Ext;
    NDIS_STATUS        Status;
    BOOLEAN            SharesLowerName;
    extern VOID Ndis6BindAllProtocolsToAdapter(PLOGICAL_ADAPTER);

    Status = Ndis6CreateImInstance(DriverBlock, DeviceName, DeviceContext, &Adapter,
                                   &SharesLowerName);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    /* An instance under the adapter's own name has its class key already */
    Ndis6ImSeedTcpipRegistry(DeviceName, !SharesLowerName);

    Status = Ndis6CallMiniportInitializeEx(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        Ndis6DestroyLogicalAdapter(Adapter);
        return Status;
    }

    Ext = NDIS6_EXT(Adapter);
    if (Ext != NULL)
        Ext->Initialized = TRUE;

    Ndis6CallMiniportRestartEx(Adapter);

    /* Bind every registered native NDIS 6 protocol; legacy NDIS 5 protocols
     * bind separately via their own Linkage\Bind list. */
    Ndis6BindAllProtocolsToAdapter(Adapter);

    {
        extern VOID ndisRebindAllProtocols(VOID);
        ndisRebindAllProtocols();
    }

    return NDIS_STATUS_SUCCESS;
}

/* EOF */
