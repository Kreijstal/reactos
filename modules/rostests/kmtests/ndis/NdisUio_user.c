/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for the frames and requests of programs (NDISUIO)
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

/*
 * Uses the loopback adapter of ndis5loop_drv: what is sent is received again.
 * tcpip is bound to it as well, so other frames than those of the test may
 * arrive at any time.
 */

#include <kmt_test.h>
#include <strsafe.h>
#include <winioctl.h>
#include <ntddndis.h>
#include <nuiouser.h>

#include "../kmtest/kmtest.h"
#include "NdisDevice.h"
#include "Ndis5Loop.h"

#define SERVICE_NAME        L"KmtNdis5Loop"
#define SERVICE_KEY         L"SYSTEM\\CurrentControlSet\\Services\\" SERVICE_NAME
#define ADAPTER_GUID        L"{6E4E4358-0000-4000-8000-000000000500}"
#define ADAPTER_NAME        L"\\Device\\" ADAPTER_GUID

static const NDIS_TEST_DEVICE LoopDevice =
{
    SERVICE_NAME,
    L"0950",
    ADAPTER_GUID,
    L"NDIS 5 loopback test adapter"
};

/* In ndis.h here, and in ntddndis.h in newer Windows headers */
#ifndef NDIS_PACKET_TYPE_DIRECTED
#define NDIS_PACKET_TYPE_DIRECTED   0x00000001
#define NDIS_PACKET_TYPE_BROADCAST  0x00000008
#endif

#define FRAME_MAX           1514
#define FRAME_MAGIC         0x4F49554E
#define MAX_QUEUED          256     /* NDISUIO_MAX_QUEUED_PACKETS */
#define REQUEST_THREADS     4
#define REQUEST_ROUNDS      200

#include <pshpack1.h>
typedef struct _TEST_FRAME
{
    UCHAR Destination[6];
    UCHAR Source[6];
    USHORT Type;
    ULONG Magic;
    ULONG Sequence;
    UCHAR Data[FRAME_MAX - 22];
} TEST_FRAME, *PTEST_FRAME;
#include <poppack.h>

C_ASSERT(sizeof(TEST_FRAME) == FRAME_MAX);

static const UCHAR AdapterAddress[6] = NDIS5LOOP_ADDRESS;
static ULONG NextSequence = 1;

static
HANDLE
OpenNdisuio(VOID)
{
    HANDLE Handle = CreateFileW(L"\\\\.\\Ndisuio", GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                                FILE_FLAG_OVERLAPPED, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "Opening NDISUIO failed with %lu\n", GetLastError());
    return Handle;
}

/* Waits for the end of a request that was started, and returns its error */
static
DWORD
FinishIo(
    _In_ HANDLE Handle,
    _In_ BOOL Ok,
    _In_ LPOVERLAPPED Overlapped,
    _Out_ PDWORD Transferred)
{
    DWORD Error = Ok ? ERROR_SUCCESS : GetLastError();

    *Transferred = 0;
    if (Error != ERROR_SUCCESS && Error != ERROR_IO_PENDING)
        return Error;
    if (WaitForSingleObject(Overlapped->hEvent, 20000) != WAIT_OBJECT_0)
    {
        ok(FALSE, "The request does not end\n");
        CancelIo(Handle);
    }
    if (!GetOverlappedResult(Handle, Overlapped, Transferred, TRUE))
        return GetLastError();
    return ERROR_SUCCESS;
}

static
DWORD
Control(
    _In_ HANDLE Handle,
    _In_ DWORD Code,
    _In_ PVOID In,
    _In_ DWORD InLength,
    _Out_ PVOID Out,
    _In_ DWORD OutLength,
    _Out_ PDWORD Transferred)
{
    OVERLAPPED Overlapped = { 0 };
    DWORD Error;
    BOOL Ok;

    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Ok = DeviceIoControl(Handle, Code, In, InLength, Out, OutLength, NULL, &Overlapped);
    Error = FinishIo(Handle, Ok, &Overlapped, Transferred);
    CloseHandle(Overlapped.hEvent);
    return Error;
}

static
DWORD
ReadWrite(
    _In_ HANDLE Handle,
    _In_ BOOLEAN Write,
    _Inout_ PVOID Buffer,
    _In_ DWORD Length,
    _Out_ PDWORD Transferred)
{
    OVERLAPPED Overlapped = { 0 };
    DWORD Error;
    BOOL Ok;

    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Ok = Write ? WriteFile(Handle, Buffer, Length, NULL, &Overlapped) :
                 ReadFile(Handle, Buffer, Length, NULL, &Overlapped);
    Error = FinishIo(Handle, Ok, &Overlapped, Transferred);
    CloseHandle(Overlapped.hEvent);
    return Error;
}

static
DWORD
ReadTimeout(
    _In_ HANDLE Handle,
    _In_ ULONG Timeout,
    _Out_ PTEST_FRAME Frame,
    _Out_ PDWORD Transferred)
{
    return Control(Handle, IOCTL_NDISUIO_READ_PACKET_TIMEOUT, &Timeout, sizeof(Timeout),
                   Frame, sizeof(*Frame), Transferred);
}

static
DWORD
OpenAdapter(
    _In_ HANDLE Handle,
    _In_ PCWSTR Name)
{
    DWORD Transferred;

    return Control(Handle, IOCTL_NDISUIO_OPEN_DEVICE, (PVOID)Name,
                   (DWORD)(wcslen(Name) * sizeof(WCHAR)), NULL, 0, &Transferred);
}

static
VOID
SetFilter(
    _In_ HANDLE Handle)
{
    ULONG Buffer[2] = { OID_GEN_CURRENT_PACKET_FILTER,
                        NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST };
    DWORD Transferred, Error;

    Error = Control(Handle, IOCTL_NDISUIO_SET_OID_VALUE, Buffer, sizeof(Buffer),
                    Buffer, sizeof(Buffer), &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
}

static
ULONG
SendFrame(
    _In_ HANDLE Handle,
    _In_ ULONG Length)
{
    TEST_FRAME Frame;
    DWORD Transferred, Error;
    ULONG i;

    RtlFillMemory(Frame.Destination, sizeof(Frame.Destination), 0xFF);
    RtlCopyMemory(Frame.Source, AdapterAddress, sizeof(Frame.Source));
    Frame.Type = 0xB588;
    Frame.Magic = FRAME_MAGIC;
    Frame.Sequence = NextSequence++;
    for (i = 0; i < sizeof(Frame.Data); i++)
        Frame.Data[i] = (UCHAR)(Frame.Sequence + i);

    Error = ReadWrite(Handle, TRUE, &Frame, Length, &Transferred);
    ok(Error == ERROR_SUCCESS, "Sending %lu bytes failed with %lu\n", Length, Error);
    ok(Transferred == Length, "%lu of %lu bytes sent\n", Transferred, Length);
    return Frame.Sequence;
}

static
BOOLEAN
IsTestFrame(
    _In_ const TEST_FRAME *Frame,
    _In_ DWORD Length)
{
    return Length >= FIELD_OFFSET(TEST_FRAME, Data) &&
           Frame->Type == 0xB588 && Frame->Magic == FRAME_MAGIC;
}

/* Starts a read that waits for a frame: there is none now */
static
BOOLEAN
StartRead(
    _In_ HANDLE Handle,
    _Out_ PTEST_FRAME Frame,
    _Inout_ LPOVERLAPPED Overlapped)
{
    DWORD Transferred;
    ULONG i;

    for (i = 0; i < 2 * MAX_QUEUED; i++)
    {
        RtlZeroMemory(Frame, sizeof(*Frame));
        ResetEvent(Overlapped->hEvent);
        if (!ReadFile(Handle, Frame, sizeof(*Frame), NULL, Overlapped))
        {
            ok(GetLastError() == ERROR_IO_PENDING, "ReadFile failed with %lu\n", GetLastError());
            return GetLastError() == ERROR_IO_PENDING;
        }
        GetOverlappedResult(Handle, Overlapped, &Transferred, TRUE);
    }
    ok(FALSE, "Too many frames\n");
    return FALSE;
}

static
VOID
TestUnopened(
    _In_ HANDLE Handle)
{
    TEST_FRAME Frame = { { 0 } };
    ULONG Oid[2] = { OID_GEN_LINK_SPEED, 0 };
    DWORD Transferred, Error;

    trace("Without an adapter\n");
    Error = ReadTimeout(Handle, 100, &Frame, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = Control(Handle, IOCTL_NDISUIO_QUERY_OID_VALUE, Oid, sizeof(Oid), Oid, sizeof(Oid), &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = ReadWrite(Handle, TRUE, &Frame, 60, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = ReadWrite(Handle, FALSE, &Frame, sizeof(Frame), &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
}

/* Returns the name of another adapter, or an empty string */
static
VOID
TestBindings(
    _In_ HANDLE Handle,
    _Out_writes_bytes_(OtherSize) PWSTR Other,
    _In_ ULONG OtherSize)
{
    ULONGLONG Buffer[128];
    PNDISUIO_QUERY_BINDING Binding = (PNDISUIO_QUERY_BINDING)Buffer;
    DWORD Transferred, Error;
    BOOLEAN Found = FALSE;
    PCWSTR Name;
    ULONG i;

    Other[0] = UNICODE_NULL;
    for (i = 0; i < 64; i++)
    {
        RtlZeroMemory(Buffer, sizeof(Buffer));
        Binding->BindingIndex = i;
        Error = Control(Handle, IOCTL_NDISUIO_QUERY_BINDING, Binding, sizeof(Buffer),
                        Binding, sizeof(Buffer), &Transferred);
        if (Error == ERROR_NO_MORE_ITEMS)
            break;
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
        if (Error != ERROR_SUCCESS)
            return;
        Name = (PCWSTR)((PUCHAR)Binding + Binding->DeviceNameOffset);
        if (!_wcsicmp(Name, ADAPTER_NAME))
            Found = TRUE;
        else
            StringCbCopyW(Other, OtherSize, Name);
    }
    ok(Found, "NDISUIO is not bound to the test adapter\n");
}

static
VOID
TestOpen(
    _In_ HANDLE Handle,
    _In_ PCWSTR Other)
{
    static WCHAR Long[0x8010];
    DWORD Transferred, Error;
    HANDLE Second;

    trace("Open\n");
    Error = OpenAdapter(Handle, L"\\Device\\KmtNoSuchAdapter");
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = Control(Handle, IOCTL_NDISUIO_OPEN_DEVICE, ADAPTER_NAME, 1, NULL, 0, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = Control(Handle, IOCTL_NDISUIO_OPEN_DEVICE, ADAPTER_NAME, sizeof(ADAPTER_NAME) - 1,
                    NULL, 0, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);

    /* The length does not fit into an UNICODE_STRING, its low half would */
    StringCbCopyW(Long, sizeof(Long), ADAPTER_NAME);
    Error = Control(Handle, IOCTL_NDISUIO_OPEN_DEVICE, Long,
                    0x10000 + (DWORD)(wcslen(ADAPTER_NAME) * sizeof(WCHAR)), NULL, 0, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);

    Error = OpenAdapter(Handle, ADAPTER_NAME);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);

    /* One adapter per handle, one handle per adapter */
    Error = OpenAdapter(Handle, ADAPTER_NAME);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    if (Other[0] != UNICODE_NULL)
    {
        Error = OpenAdapter(Handle, Other);
        ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    }
    else
    {
        skip(FALSE, "No other adapter\n");
    }
    Second = OpenNdisuio();
    Error = OpenAdapter(Second, ADAPTER_NAME);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    CloseHandle(Second);
}

static
VOID
TestFrames(
    _In_ HANDLE Handle)
{
    static const ULONG Lengths[] = { 60, 64, 78, 79, 500, FRAME_MAX - 1, FRAME_MAX };
    UCHAR TooLong[FRAME_MAX + 1] = { 0 };
    DWORD Transferred, Error, Start, Time;
    TEST_FRAME Frame;
    ULONG i, j, Sequence;
    BOOLEAN Found;

    trace("Frames\n");
    for (i = 0; i < RTL_NUMBER_OF(Lengths); i++)
    {
        Sequence = SendFrame(Handle, Lengths[i]);
        Found = FALSE;
        for (j = 0; j < MAX_QUEUED && !Found; j++)
        {
            /* Both ways to read */
            RtlZeroMemory(&Frame, sizeof(Frame));
            Error = (i & 1) ? ReadWrite(Handle, FALSE, &Frame, sizeof(Frame), &Transferred) :
                              ReadTimeout(Handle, 5000, &Frame, &Transferred);
            if (Error != ERROR_SUCCESS)
                break;
            Found = IsTestFrame(&Frame, Transferred) && Frame.Sequence == Sequence;
        }
        ok(Found, "%lu bytes: frame not received, error %lu\n", Lengths[i], Error);
        if (!Found)
            continue;
        ok_eq_ulong(Transferred, Lengths[i]);
        for (j = 0; j < Lengths[i] - FIELD_OFFSET(TEST_FRAME, Data); j++)
        {
            if (Frame.Data[j] != (UCHAR)(Sequence + j))
                break;
        }
        ok(j == Lengths[i] - FIELD_OFFSET(TEST_FRAME, Data), "%lu bytes: wrong at %lu\n", Lengths[i], j);
    }

    Error = ReadWrite(Handle, TRUE, TooLong, 0, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INSUFFICIENT_BUFFER);
    Error = ReadWrite(Handle, TRUE, TooLong, 13, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INSUFFICIENT_BUFFER);
    Error = ReadWrite(Handle, TRUE, TooLong, sizeof(TooLong), &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_USER_BUFFER);

    trace("Timeout\n");
    for (i = 0; i < 2 * MAX_QUEUED; i++)
    {
        Start = GetTickCount();
        Error = ReadTimeout(Handle, 300, &Frame, &Transferred);
        Time = GetTickCount() - Start;
        if (Error != ERROR_SUCCESS)
            break;
    }
    ok_eq_ulong(Error, (ULONG)ERROR_SEM_TIMEOUT);
    ok(Time >= 250 && Time < 5000, "Timeout after %lu ms\n", Time);
}

static
VOID
TestPendingReads(
    _In_ HANDLE Handle)
{
    TEST_FRAME Frames[2];
    OVERLAPPED Overlapped[2] = { { 0 } };
    HANDLE Events[2];
    DWORD Transferred, Wait;
    ULONG i;

    for (i = 0; i < 2; i++)
        Events[i] = Overlapped[i].hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

    trace("Cancel\n");
    if (StartRead(Handle, &Frames[0], &Overlapped[0]))
    {
        ok(CancelIo(Handle), "CancelIo failed with %lu\n", GetLastError());
        Wait = WaitForSingleObject(Events[0], 5000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        /* Or another frame was faster */
        if (!GetOverlappedResult(Handle, &Overlapped[0], &Transferred, TRUE))
            ok_eq_ulong(GetLastError(), (ULONG)ERROR_OPERATION_ABORTED);
        else
            ok(!IsTestFrame(&Frames[0], Transferred), "Received a frame that nobody sent\n");
    }

    trace("Two reads\n");
    if (StartRead(Handle, &Frames[0], &Overlapped[0]))
    {
        if (StartRead(Handle, &Frames[1], &Overlapped[1]))
        {
            SendFrame(Handle, 100);
            SendFrame(Handle, 100);
            Wait = WaitForMultipleObjects(2, Events, TRUE, 5000);
            ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        }
        CancelIo(Handle);
        WaitForMultipleObjects(2, Events, TRUE, 5000);
    }

    for (i = 0; i < 2; i++)
        CloseHandle(Events[i]);
}

static
VOID
TestQueue(
    _Inout_ PHANDLE Handle)
{
    ULONG First, Last = 0, Seen = 0, Count = 0, i;
    DWORD Transferred, Error;
    TEST_FRAME Frame;

    trace("Queue\n");
    First = NextSequence;
    for (i = 0; i < MAX_QUEUED + 64; i++)
    {
        Last = SendFrame(*Handle, 100);
        /* The adapter has room for 64 frames */
        if (i % 16 == 15)
            Sleep(20);
    }
    Sleep(100);
    while (Count < 4 * MAX_QUEUED)
    {
        Error = ReadTimeout(*Handle, 0, &Frame, &Transferred);
        if (Error != ERROR_SUCCESS)
            break;
        if (Count == 0 && IsTestFrame(&Frame, Transferred))
            ok(Frame.Sequence > First, "The oldest frame is still there\n");
        if (IsTestFrame(&Frame, Transferred))
            Seen = Frame.Sequence;
        Count++;
    }
    ok_eq_ulong(Error, (ULONG)ERROR_SEM_TIMEOUT);
    ok(Count >= MAX_QUEUED / 2 && Count <= MAX_QUEUED + 8, "%lu frames queued\n", Count);
    ok_eq_ulong(Seen, Last);

    /* The next one does not get what was for us */
    SendFrame(*Handle, 100);
    Sleep(100);
    CloseHandle(*Handle);
    *Handle = OpenNdisuio();
    Error = OpenAdapter(*Handle, ADAPTER_NAME);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    for (i = 0; i < 16; i++)
    {
        Error = ReadTimeout(*Handle, 100, &Frame, &Transferred);
        if (Error != ERROR_SUCCESS)
            break;
        ok(!IsTestFrame(&Frame, Transferred), "Frame %lu is for a closed handle\n", Frame.Sequence);
    }
}

static volatile LONG WrongAnswers;
static volatile LONG RequestErrors;

static
DWORD
WINAPI
RequestThread(
    _In_ PVOID Context)
{
    struct
    {
        ULONG Oid;
        UCHAR Data[8];
    } Query;
    DWORD Transferred, Error;
    ULONG i;

    for (i = 0; i < REQUEST_ROUNDS; i++)
    {
        RtlZeroMemory(&Query, sizeof(Query));
        /* Every 50th one is pending for a while */
        Query.Oid = (i % 50 == 49) ? OID_GEN_XMIT_ERROR : OID_802_3_CURRENT_ADDRESS;
        Error = Control(Context, IOCTL_NDISUIO_QUERY_OID_VALUE, &Query, sizeof(Query),
                        &Query, sizeof(Query), &Transferred);
        if (Error != ERROR_SUCCESS)
            InterlockedIncrement(&RequestErrors);
        else if (i % 50 != 49 &&
                 (Transferred != sizeof(ULONG) + sizeof(AdapterAddress) ||
                  !RtlEqualMemory(Query.Data, AdapterAddress, sizeof(AdapterAddress))))
            InterlockedIncrement(&WrongAnswers);
    }
    return 0;
}

static
VOID
TestRequests(
    _In_ HANDLE Handle)
{
    HANDLE Threads[REQUEST_THREADS];
    NDIS5LOOP_RESULTS Results;
    HANDLE Driver;
    DWORD Transferred, Wait;
    ULONG i;

    trace("Requests at the same time\n");
    Driver = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Driver != INVALID_HANDLE_VALUE, "Opening the device failed with %lu\n", GetLastError());
    ok(DeviceIoControl(Driver, IOCTL_NDIS5LOOP_SLOW_QUERIES, NULL, 0, &Results, sizeof(Results),
                       &Transferred, NULL), "IOCTL_NDIS5LOOP_SLOW_QUERIES failed with %lu\n", GetLastError());

    for (i = 0; i < REQUEST_THREADS; i++)
        Threads[i] = CreateThread(NULL, 0, RequestThread, Handle, 0, NULL);
    for (i = 0; i < 200; i++)
        SendFrame(Handle, 100);
    Wait = WaitForMultipleObjects(REQUEST_THREADS, Threads, TRUE, 60000);
    ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
    for (i = 0; i < REQUEST_THREADS; i++)
        CloseHandle(Threads[i]);
    ok_eq_long(RequestErrors, 0L);
    ok_eq_long(WrongAnswers, 0L);
    CloseHandle(Driver);
}

/* CloseHandle ends a read */
static
VOID
TestClose(
    _Inout_ PHANDLE Handle)
{
    OVERLAPPED Overlapped = { 0 };
    TEST_FRAME Frame;
    DWORD Wait, Error;

    trace("Close\n");
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (StartRead(*Handle, &Frame, &Overlapped))
    {
        CloseHandle(*Handle);
        Wait = WaitForSingleObject(Overlapped.hEvent, 5000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        ok_eq_hex((NTSTATUS)Overlapped.Internal, STATUS_CANCELLED);

        *Handle = OpenNdisuio();
        Error = OpenAdapter(*Handle, ADAPTER_NAME);
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    }
    CloseHandle(Overlapped.hEvent);
}

/* The adapter goes away while a program reads from it */
static
VOID
TestRemoval(
    _In_ HANDLE Handle,
    _In_ DEVINST DevInst,
    _In_ PWSTR InstanceId,
    _Inout_ SC_HANDLE *Service)
{
    OVERLAPPED Overlapped = { 0 };
    TEST_FRAME Frame;
    DWORD Transferred, Wait, Error;
    BOOLEAN Reading;

    trace("Removal\n");
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Reading = StartRead(Handle, &Frame, &Overlapped);

    RemoveNdisDevice(FALSE, DevInst, InstanceId, Service);

    if (Reading)
    {
        Wait = WaitForSingleObject(Overlapped.hEvent, 5000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        if (!GetOverlappedResult(Handle, &Overlapped, &Transferred, FALSE))
            ok_eq_ulong(GetLastError(), (ULONG)ERROR_DEVICE_REMOVED);
    }
    CloseHandle(Overlapped.hEvent);

    Error = ReadTimeout(Handle, 100, &Frame, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = ReadWrite(Handle, TRUE, &Frame, 60, &Transferred);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    Error = OpenAdapter(Handle, ADAPTER_NAME);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
}

/* Unloads the driver and loads it again. It is bound to an adapter while
 * there is traffic, NDIS must not call it anymore */
static
VOID
TestUnload(VOID)
{
    SERVICE_STATUS Status = { 0 };
    SC_HANDLE Manager, Service;
    ULONGLONG Buffer[128] = { 0 };
    DWORD Transferred, Error;
    HANDLE Handle;
    ULONG i;

    trace("Unload\n");
    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    Service = OpenServiceW(Manager, L"Ndisuio", SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS);
    ok(Service != NULL, "Opening the service failed with %lu\n", GetLastError());
    if (Service == NULL)
    {
        CloseServiceHandle(Manager);
        return;
    }

    ok(ControlService(Service, SERVICE_CONTROL_STOP, &Status), "Stop failed with %lu\n", GetLastError());
    for (i = 0; i < 50; i++)
    {
        if (QueryServiceStatus(Service, &Status) && Status.dwCurrentState == SERVICE_STOPPED)
            break;
        Sleep(100);
    }
    ok_eq_ulong(Status.dwCurrentState, (ULONG)SERVICE_STOPPED);
    Handle = CreateFileW(L"\\\\.\\Ndisuio", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    ok(Handle == INVALID_HANDLE_VALUE, "The device is still there\n");
    if (Handle != INVALID_HANDLE_VALUE)
        CloseHandle(Handle);
    Sleep(1000);

    ok(StartServiceW(Service, 0, NULL), "Start failed with %lu\n", GetLastError());
    Handle = OpenNdisuio();
    if (Handle != INVALID_HANDLE_VALUE)
    {
        /* Bound again, if there is an adapter */
        Error = Control(Handle, IOCTL_NDISUIO_QUERY_BINDING, Buffer, sizeof(Buffer),
                        Buffer, sizeof(Buffer), &Transferred);
        ok(Error == ERROR_SUCCESS || Error == ERROR_NO_MORE_ITEMS, "Query failed with %lu\n", Error);
        trace("Bound again: %lu\n", Error);
        CloseHandle(Handle);
    }
    CloseServiceHandle(Service);
    CloseServiceHandle(Manager);
}

START_TEST(NdisUio)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN], Other[MAX_PATH];
    SC_HANDLE Service = NULL;
    DWORD Error, Zero = 0;
    DEVINST DevInst;
    HANDLE Handle;
    HKEY Key;

    Handle = OpenNdisuio();
    if (Handle == INVALID_HANDLE_VALUE)
        return;
    TestUnopened(Handle);

    Error = KmtCreateService(SERVICE_NAME, L"ndis5loop_drv.sys", NULL, &Service);
    if (Error == ERROR_SERVICE_EXISTS)
        Error = ERROR_SUCCESS;
    ok_eq_int(Error, ERROR_SUCCESS);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SERVICE_KEY, 0, KEY_SET_VALUE, &Key) == ERROR_SUCCESS)
    {
        RegSetValueExW(Key, NDIS5LOOP_FAIL_OID, 0, REG_DWORD, (const BYTE *)&Zero, sizeof(Zero));
        RegCloseKey(Key);
    }
    if (!InstallNdisDevice(&LoopDevice, FALSE, &DevInst, InstanceId))
    {
        skip(FALSE, "No test device\n");
        CloseHandle(Handle);
        return;
    }

    TestBindings(Handle, Other, sizeof(Other));
    TestOpen(Handle, Other);
    SetFilter(Handle);
    TestFrames(Handle);
    TestPendingReads(Handle);
    TestQueue(&Handle);
    TestRequests(Handle);
    TestClose(&Handle);
    TestRemoval(Handle, DevInst, InstanceId, &Service);
    CloseHandle(Handle);

    if (Service)
        KmtDeleteService(SERVICE_NAME, &Service);

    TestUnload();
}
