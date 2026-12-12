/*
 * PROJECT:     ReactOS Configuration Manager
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Device-handle notification transport for the optional Bluetooth pairing PDO
 */
#define _CFGMGR32_
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <ndk/obfuncs.h>
#include <reactos/bthnotify.h>

typedef struct _CM_BT_SUBSCRIPTION
{
    struct _CM_BT_SUBSCRIPTION *Next;
    HANDLE Device;
    HANDLE Stop;
    HANDLE Ready;
    HANDLE Thread;
    DWORD ThreadId;
    PCM_NOTIFY_CALLBACK Callback;
    PVOID Context;
} CM_BT_SUBSCRIPTION;

static CM_BT_SUBSCRIPTION *Subscriptions;
static volatile LONG ListLock;

static void
LockList(void)
{
    while (InterlockedCompareExchange(&ListLock, 1, 0))
        Sleep(1);
}

static BOOL
IsPairingDevice(HANDLE Device)
{
    static const WCHAR Target[] = L"\\Device\\WINEBTHAUTH";
    struct
    {
        OBJECT_NAME_INFORMATION Info;
        WCHAR Buffer[128];
    } Name;
    ULONG Length;

    return NT_SUCCESS(NtQueryObject(Device, ObjectNameInformation, &Name, sizeof(Name), &Length)) &&
           Name.Info.Name.Length == sizeof(Target) - sizeof(WCHAR) &&
           !memcmp(Name.Info.Name.Buffer, Target, sizeof(Target) - sizeof(WCHAR));
}

static BOOL
SetPairingEvent(HANDLE Device, HANDLE Event)
{
    ULONGLONG Value = (ULONG_PTR)Event;
    DWORD Bytes;

    return DeviceIoControl(Device, IOCTL_BTH_AUTH_EVENT, &Value, sizeof(Value),
                           NULL, 0, &Bytes, NULL);
}

static DWORD WINAPI
NotificationWorker(PVOID Parameter)
{
    CM_BT_SUBSCRIPTION *Sub = Parameter;
    HANDLE Events[] = { Sub->Stop, Sub->Ready };
    BTH_AUTH_EVENT Packet;
    union
    {
        CM_NOTIFY_EVENT_DATA Event;
        BYTE Buffer[sizeof(CM_NOTIFY_EVENT_DATA) + BTH_AUTH_MAX_DATA];
    } Data;
    DWORD Bytes, Size;

    while (WaitForMultipleObjects(2, Events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
    {
        if (!DeviceIoControl(Sub->Device, IOCTL_BTH_AUTH_NEXT, NULL, 0,
                             &Packet, sizeof(Packet), &Bytes, NULL))
            break;
        if (Bytes < FIELD_OFFSET(BTH_AUTH_EVENT, Data) ||
            Packet.DataSize > sizeof(Packet.Data) ||
            Bytes != FIELD_OFFSET(BTH_AUTH_EVENT, Data) + Packet.DataSize)
            continue;

        Size = FIELD_OFFSET(CM_NOTIFY_EVENT_DATA, u.DeviceHandle.Data) + Packet.DataSize;
        ZeroMemory(&Data, sizeof(Data));
        Data.Event.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
        Data.Event.u.DeviceHandle.EventGuid = Packet.EventGuid;
        Data.Event.u.DeviceHandle.NameOffset = -1;
        Data.Event.u.DeviceHandle.DataSize = Packet.DataSize;
        CopyMemory(Data.Event.u.DeviceHandle.Data, Packet.Data, Packet.DataSize);
        Sub->Callback((HCMNOTIFICATION)Sub, Sub->Context, CM_NOTIFY_ACTION_DEVICECUSTOMEVENT,
                      &Data.Event, Size);
    }
    return 0;
}

static void
DestroySubscription(CM_BT_SUBSCRIPTION *Sub)
{
    if (Sub->Thread)
        CloseHandle(Sub->Thread);
    if (Sub->Device)
        CloseHandle(Sub->Device);
    if (Sub->Ready)
        CloseHandle(Sub->Ready);
    if (Sub->Stop)
        CloseHandle(Sub->Stop);
    HeapFree(GetProcessHeap(), 0, Sub);
}

CONFIGRET
RegisterPairingNotification(HANDLE Device, PVOID Context, PCM_NOTIFY_CALLBACK Callback,
                            PHCMNOTIFICATION Result)
{
    CM_BT_SUBSCRIPTION *Sub;
    HANDLE Process = GetCurrentProcess();
    CONFIGRET Status = CR_OUT_OF_MEMORY;

    if (!Device || Device == INVALID_HANDLE_VALUE)
        return CR_INVALID_DATA;
    Sub = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Sub));
    if (!Sub)
        return CR_OUT_OF_MEMORY;
    if (!DuplicateHandle(Process, Device, Process, &Sub->Device, 0, FALSE, DUPLICATE_SAME_ACCESS))
    {
        Status = CR_INVALID_DATA;
        goto failed;
    }
    if (!IsPairingDevice(Sub->Device))
    {
        Status = CR_CALL_NOT_IMPLEMENTED;
        goto failed;
    }
    Sub->Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    Sub->Ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!Sub->Stop || !Sub->Ready)
        goto failed;
    Sub->Callback = Callback;
    Sub->Context = Context;
    if (!SetPairingEvent(Sub->Device, Sub->Ready))
    {
        Status = CR_FAILURE;
        goto failed;
    }
    Sub->Thread = CreateThread(NULL, 0, NotificationWorker, Sub, 0, &Sub->ThreadId);
    if (!Sub->Thread)
    {
        SetPairingEvent(Sub->Device, NULL);
        goto failed;
    }
    LockList();
    Sub->Next = Subscriptions;
    Subscriptions = Sub;
    *Result = (HCMNOTIFICATION)Sub;
    InterlockedExchange(&ListLock, 0);
    return CR_SUCCESS;

failed:
    DestroySubscription(Sub);
    return Status;
}

CONFIGRET
UnregisterPairingNotification(HCMNOTIFICATION Handle)
{
    CM_BT_SUBSCRIPTION **Link, *Sub;

    LockList();
    for (Link = &Subscriptions; *Link; Link = &(*Link)->Next)
    {
        if ((HCMNOTIFICATION)*Link == Handle)
            break;
    }
    Sub = *Link;
    if (!Sub || Sub->ThreadId == GetCurrentThreadId())
    {
        InterlockedExchange(&ListLock, 0);
        return CR_INVALID_DATA;
    }
    *Link = Sub->Next;
    InterlockedExchange(&ListLock, 0);

    /* No locks across callback completion. The worker never waits in a
     * pending driver read, so cancellation is independent of radio traffic. */
    SetEvent(Sub->Stop);
    WaitForSingleObject(Sub->Thread, INFINITE);
    SetPairingEvent(Sub->Device, NULL);
    DestroySubscription(Sub);
    return CR_SUCCESS;
}
