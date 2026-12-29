/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Send requests with bad buffers and sizes to the handlers of ks.sys
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <kmt_test.h>
#include <windef.h>
#include <ks.h>
#include "KsTest.h"

#define VALUE 0x1122334455667788ULL
/* no program can have memory there */
#define KERNEL_ADDRESS ((PVOID)(LONG_PTR)(LONG)0xffdf0000)

#define Zero { 0, 0, 0, { 0, 0, 0, 0, 0, 0, 0, 0 } }
static const GUID NullSet = Zero;
static const GUID TestSet = { STATIC_KSTEST_SET };
static const GUID OtherSet = { STATIC_KSTEST_OTHER_SET };
static const GUID PinSet = { STATIC_KSPROPSETID_Pin };

static PUCHAR ReadOnly, NoAccess;
static ULONG_PTR Information;

/* ok_eq_hex would send the request twice */
#define ok_status(Request, Expected) do     \
{                                           \
    NTSTATUS Result_ = Request;             \
    ok_eq_hex(Result_, Expected);           \
} while (0)

static
HANDLE
Open(
    _In_opt_ HANDLE Parent,
    _In_ PVOID Name,
    _In_ USHORT Length,
    _In_ NTSTATUS Expected)
{
    UNICODE_STRING String;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    NTSTATUS Status;

    String.Buffer = Name;
    String.Length = String.MaximumLength = Length;
    InitializeObjectAttributes(&ObjectAttributes, &String, OBJ_CASE_INSENSITIVE, Parent, NULL);
    Status = NtOpenFile(&Handle, GENERIC_READ | GENERIC_WRITE | READ_CONTROL | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    ok_eq_hex(Status, Expected);
    return NT_SUCCESS(Status) ? Handle : NULL;
}

/* Loads the driver, lets it create the device and opens this */
static
HANDLE
OpenDevice(
    _In_ DWORD ControlCode,
    _In_ PCWSTR Name)
{
    HANDLE Handle;
    DWORD Error;

    Error = KmtLoadAndOpenDriver(L"Ks", FALSE);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error)
        return NULL;
    Error = KmtSendToDriver(ControlCode);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);

    ReadOnly = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READONLY);
    NoAccess = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
    ok(ReadOnly && NoAccess, "Out of memory\n");

    Handle = Open(NULL, (PVOID)Name, (USHORT)(wcslen(Name) * sizeof(WCHAR)), STATUS_SUCCESS);
    if (!Handle)
    {
        KmtSendToDriver(ControlCode);
        KmtCloseDriver();
        KmtUnloadDriver();
    }
    return Handle;
}

static
VOID
CloseDevice(
    _In_ HANDLE Handle,
    _In_ DWORD ControlCode)
{
    DWORD Error;

    NtClose(Handle);
    Error = KmtSendToDriver(ControlCode);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    KmtCloseDriver();
    KmtUnloadDriver();
    VirtualFree(ReadOnly, 0, MEM_RELEASE);
    VirtualFree(NoAccess, 0, MEM_RELEASE);
}

static
NTSTATUS
Send(
    _In_ HANDLE Handle,
    _In_ ULONG ControlCode,
    _In_ PVOID Request,
    _In_ ULONG RequestLength,
    _Inout_ PVOID Data,
    _In_ ULONG DataLength)
{
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    IoStatus.Status = STATUS_PENDING;
    IoStatus.Information = 0;
    Status = NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &IoStatus, ControlCode, Request, RequestLength, Data, DataLength);
    Information = IoStatus.Information;
    return Status;
}

static
NTSTATUS
SendId(
    _In_ HANDLE Handle,
    _In_ ULONG ControlCode,
    _In_ const GUID *Set,
    _In_ ULONG Id,
    _In_ ULONG Flags,
    _Inout_ PVOID Data,
    _In_ ULONG DataLength)
{
    KSIDENTIFIER Request;

    Request.Set = *Set;
    Request.Id = Id;
    Request.Flags = Flags;
    return Send(Handle, ControlCode, &Request, sizeof(Request), Data, DataLength);
}

/* The list of sets, for all three kinds of requests */
static
VOID
TestSetSupport(
    _In_ HANDLE Handle,
    _In_ ULONG ControlCode,
    _In_ const GUID *SecondSet)
{
    static const ULONG TooSmall[] = { 1, 3, 5, 16, 2 * sizeof(GUID) - 1 };
    GUID Sets[3];
    NTSTATUS Status;
    ULONG i;

#define SETSUPPORT(Buffer, Length) SendId(Handle, ControlCode, &NullSet, 0, KSPROPERTY_TYPE_SETSUPPORT, Buffer, Length)
    /* the size, in two ways */
    Status = SETSUPPORT(NULL, 0);
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    ok_eq_ulongptr(Information, 2 * sizeof(GUID));

    RtlFillMemory(Sets, sizeof(Sets), 0x55);
    Status = SETSUPPORT(Sets, sizeof(ULONG));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Information, sizeof(ULONG));
    ok_eq_ulong(Sets[0].Data1, (ULONG)(2 * sizeof(GUID)));
    ok_eq_hex(Sets[0].Data2, 0x5555);

    for (i = 0; i < RTL_NUMBER_OF(TooSmall); i++)
    {
        RtlFillMemory(Sets, sizeof(Sets), 0x55);
        Status = SETSUPPORT(Sets, TooSmall[i]);
        ok(Status == STATUS_BUFFER_TOO_SMALL, "Length %lu: status 0x%lx\n", TooSmall[i], Status);
        ok(Sets[0].Data1 == 0x55555555 && Sets[2].Data1 == 0x55555555, "Length %lu: the buffer has changed\n", TooSmall[i]);
    }

    Status = SETSUPPORT(Sets, sizeof(Sets));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Information, 2 * sizeof(GUID));
    ok(IsEqualGUID(&Sets[0], &TestSet), "Wrong first set\n");
    ok(IsEqualGUID(&Sets[1], SecondSet), "Wrong second set\n");
    ok_eq_hex(Sets[2].Data1, 0x55555555UL);

    ok_status(SETSUPPORT(NULL, sizeof(Sets)), STATUS_ACCESS_VIOLATION);
    ok_status(SETSUPPORT(NoAccess, sizeof(Sets)), STATUS_ACCESS_VIOLATION);
    ok_status(SETSUPPORT(ReadOnly, sizeof(Sets)), STATUS_ACCESS_VIOLATION);
    ok_status(SETSUPPORT(KERNEL_ADDRESS, sizeof(Sets)), STATUS_ACCESS_VIOLATION);
#undef SETSUPPORT
}

/* Requests that are not there, or not all there */
static
VOID
TestBadRequest(
    _In_ HANDLE Handle,
    _In_ ULONG ControlCode)
{
    KSIDENTIFIER Request;
    ULONGLONG Value;

    ok_status(Send(Handle, ControlCode, NULL, sizeof(Request), &Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(Send(Handle, ControlCode, NoAccess, sizeof(Request), &Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(Send(Handle, ControlCode, KERNEL_ADDRESS, sizeof(Request), &Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    /* it ends behind the page */
    ok_status(Send(Handle, ControlCode, NoAccess - 8, sizeof(Request), &Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);

    Request.Set = TestSet;
    Request.Id = 0;
    Request.Flags = KSPROPERTY_TYPE_GET;
    if (ControlCode != IOCTL_KS_ENABLE_EVENT)
    {
        ok_status(Send(Handle, ControlCode, &Request, sizeof(Request) - 1, &Value, sizeof(Value)), STATUS_INVALID_BUFFER_SIZE);
        ok_status(Send(Handle, ControlCode, NULL, 0, &Value, sizeof(Value)), STATUS_INVALID_BUFFER_SIZE);

        /* both lengths together do not fit into 32 bits */
        ok_status(Send(Handle, ControlCode, &Request, 0xffffffff, &Value, sizeof(Value)), STATUS_INVALID_BUFFER_SIZE);
        ok_status(Send(Handle, ControlCode, &Request, sizeof(Request), &Value, 0xffffffff), STATUS_INVALID_BUFFER_SIZE);
        ok_status(Send(Handle, ControlCode, &Request, sizeof(Request), &Value, 0xfffffff0), STATUS_INVALID_BUFFER_SIZE);
    }
}

START_TEST(KsPropertyRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    ULONGLONG Value[2];
    NTSTATUS Status;

    if (!Handle)
        return;

#define VALUE_REQUEST(Flags, Buffer, Length) SendId(Handle, IOCTL_KS_PROPERTY, &TestSet, KSTEST_PROPERTY_VALUE, Flags, Buffer, Length)
    Value[0] = VALUE;
    Status = VALUE_REQUEST(KSPROPERTY_TYPE_SET, Value, sizeof(Value[0]));
    ok_eq_hex(Status, STATUS_SUCCESS);
    Value[0] = Value[1] = 0;
    Status = VALUE_REQUEST(KSPROPERTY_TYPE_GET, Value, sizeof(Value));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Information, sizeof(Value[0]));
    ok(Value[0] == VALUE && Value[1] == 0, "Got 0x%I64x 0x%I64x\n", Value[0], Value[1]);

    /* the value does not fit */
    Value[0] = 0;
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, Value, 4), STATUS_BUFFER_TOO_SMALL);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, Value, 5), STATUS_BUFFER_TOO_SMALL);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, NULL, 0), STATUS_BUFFER_TOO_SMALL);
    ok(Value[0] == 0, "Got 0x%I64x\n", Value[0]);

    /* a value that is not there */
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, NULL, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, ReadOnly, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET, KERNEL_ADDRESS, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_SET, NoAccess, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_SET, KERNEL_ADDRESS, sizeof(Value)), STATUS_ACCESS_VIOLATION);

    /* to set a value, it need not be writable */
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_SET, ReadOnly, sizeof(Value)), STATUS_SUCCESS);
#undef VALUE_REQUEST

    TestBadRequest(Handle, IOCTL_KS_PROPERTY);
    TestSetSupport(Handle, IOCTL_KS_PROPERTY, &PinSet);
    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

START_TEST(KsMethodRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    ULONGLONG Value[2];
    ULONG Flags, i;

    if (!Handle)
        return;

    /* what a method does with the value is up to its item, not to the program */
#define METHOD(Id, Buffer, Length) SendId(Handle, IOCTL_KS_METHOD, &TestSet, Id, KSMETHOD_TYPE_SEND, Buffer, Length)
    Value[0] = VALUE;
    ok_status(METHOD(KSTEST_METHOD_READ, Value, sizeof(Value[0])), STATUS_SUCCESS);
    Value[0] = Value[1] = 0;
    ok_status(METHOD(KSTEST_METHOD_WRITE, Value, sizeof(Value)), STATUS_SUCCESS);
    ok_eq_ulongptr(Information, sizeof(Value[0]));
    ok(Value[0] == VALUE && Value[1] == 0, "Got 0x%I64x 0x%I64x\n", Value[0], Value[1]);
    ok_status(METHOD(KSTEST_METHOD_MODIFY, Value, sizeof(Value[0])), STATUS_SUCCESS);
    ok(Value[0] == ~VALUE, "Got 0x%I64x\n", Value[0]);
    ok_status(METHOD(KSTEST_METHOD_SOURCE, Value, sizeof(Value[0])), STATUS_SUCCESS);
    ok(Value[0] == VALUE, "Got 0x%I64x\n", Value[0]);

    /* a handler that reports more bytes than there is room for */
    Value[0] = Value[1] = 0;
    ok_status(METHOD(KSTEST_METHOD_SIZE, Value, sizeof(Value[0])), STATUS_SUCCESS);
    ok_eq_ulongptr(Information, sizeof(Value[0]));
    ok(Value[0] == VALUE && Value[1] == 0, "Got 0x%I64x 0x%I64x\n", Value[0], Value[1]);
    Value[0] = 0;
    ok_status(SendId(Handle, IOCTL_KS_METHOD, &TestSet, KSTEST_METHOD_SIZE, KSMETHOD_TYPE_SEND | KSMETHOD_TYPE_TOPOLOGY, Value, sizeof(Value[0])), STATUS_BUFFER_TOO_SMALL);
    ok(Value[0] == 0 && Value[1] == 0, "Got 0x%I64x 0x%I64x\n", Value[0], Value[1]);

    for (i = KSTEST_METHOD_READ; i <= KSTEST_METHOD_SOURCE; i++)
    {
        NTSTATUS Status;

        Status = METHOD(i, Value, sizeof(Value[0]) - 1);
        ok(Status == STATUS_BUFFER_TOO_SMALL, "Method %lu, short: status 0x%lx\n", i, Status);
        Status = METHOD(i, NULL, sizeof(Value));
        ok(Status == STATUS_ACCESS_VIOLATION, "Method %lu, NULL: status 0x%lx\n", i, Status);
        Status = METHOD(i, NoAccess, sizeof(Value));
        ok(Status == STATUS_ACCESS_VIOLATION, "Method %lu, no access: status 0x%lx\n", i, Status);
        Status = METHOD(i, KERNEL_ADDRESS, sizeof(Value));
        ok(Status == STATUS_ACCESS_VIOLATION, "Method %lu, kernel: status 0x%lx\n", i, Status);
        Status = METHOD(i, ReadOnly, sizeof(Value));
        ok(Status == (i == KSTEST_METHOD_READ ? STATUS_SUCCESS : STATUS_ACCESS_VIOLATION),
           "Method %lu, read-only: status 0x%lx\n", i, Status);
    }

    /* what it is, which needs no value of the size for the method */
#define SUPPORT(Buffer, Length) SendId(Handle, IOCTL_KS_METHOD, &TestSet, KSTEST_METHOD_MODIFY, KSMETHOD_TYPE_BASICSUPPORT, Buffer, Length)
    Flags = 0;
    ok_status(SUPPORT(&Flags, sizeof(Flags)), STATUS_SUCCESS);
    ok_eq_hex(Flags, (ULONG)KSMETHOD_TYPE_MODIFY);
    ok_status(SUPPORT(&Flags, 3), STATUS_BUFFER_TOO_SMALL);
    ok_status(SUPPORT(NULL, sizeof(Flags)), STATUS_ACCESS_VIOLATION);
    ok_status(SUPPORT(ReadOnly, 64), STATUS_ACCESS_VIOLATION);
    ok_status(SUPPORT(KERNEL_ADDRESS, 64), STATUS_ACCESS_VIOLATION);
#undef SUPPORT
#undef METHOD

    TestBadRequest(Handle, IOCTL_KS_METHOD);
    TestSetSupport(Handle, IOCTL_KS_METHOD, &OtherSet);
    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

static
VOID
TestGenerate(
    _In_ HANDLE Handle,
    _In_ ULONG Id,
    _In_ ULONG TestSetOnly,
    _In_reads_(3) KSEVENTDATA *Events,
    _In_ ULONG Expected)
{
    KSTEST_GENERATE Generate;
    ULONG i;

    Generate.Id = Id;
    Generate.TestSetOnly = TestSetOnly;
    ok_status(Send(Handle, IOCTL_KSTEST_GENERATE, &Generate, sizeof(Generate), NULL, 0), STATUS_SUCCESS);
    for (i = 0; i < 3; i++)
    {
        DWORD Result = WaitForSingleObject(Events[i].EventHandle.Event, 0);

        ok(Result == ((Expected & (1 << i)) ? WAIT_OBJECT_0 : WAIT_TIMEOUT),
           "Id %lu, set %lu: event %lu gives %lu\n", Id, TestSetOnly, i, Result);
    }
}

/* Events a driver signals, and whether it learns that they go away */
static
VOID
TestEventList(
    _In_ HANDLE Handle)
{
    KSEVENTDATA Events[3];
    ULONGLONG Value = 0;
    HANDLE Second;
    ULONG i;

    RtlZeroMemory(Events, sizeof(Events));
    for (i = 0; i < RTL_NUMBER_OF(Events); i++)
    {
        Events[i].NotificationType = KSEVENTF_EVENT_HANDLE;
        Events[i].EventHandle.Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    }

#define VALUE_REQUEST(Flags) SendId(Handle, IOCTL_KS_PROPERTY, &TestSet, KSTEST_PROPERTY_VALUE, Flags, &Value, sizeof(Value))
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_SET), STATUS_SUCCESS);
    ok_status(SendId(Handle, IOCTL_KS_ENABLE_EVENT, &TestSet, 0, KSEVENT_TYPE_ENABLE, &Events[0], sizeof(Events[0])), STATUS_SUCCESS);
    ok_status(SendId(Handle, IOCTL_KS_ENABLE_EVENT, &OtherSet, 0, KSEVENT_TYPE_ENABLE, &Events[1], sizeof(Events[1])), STATUS_SUCCESS);
    ok_status(SendId(Handle, IOCTL_KS_ENABLE_EVENT, &TestSet, KSTEST_EVENT_REMOVE, KSEVENT_TYPE_ENABLE, &Events[2], sizeof(Events[2])), STATUS_SUCCESS);

    TestGenerate(Handle, 0, TRUE, Events, 1);
    TestGenerate(Handle, 0, FALSE, Events, 3);
    TestGenerate(Handle, KSTEST_EVENT_REMOVE, TRUE, Events, 4);
    TestGenerate(Handle, 2, FALSE, Events, 0);

    /* An event without a remove handler, then the one with it */
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, &Events[0], sizeof(Events[0]), NULL, 0), STATUS_SUCCESS);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET), STATUS_SUCCESS);
    ok(Value == 0, "The handler was called %I64u times\n", Value);
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, &Events[2], sizeof(Events[2]), NULL, 0), STATUS_SUCCESS);
    ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET), STATUS_SUCCESS);
    ok(Value == 1, "The handler was called %I64u times\n", Value);
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, &Events[2], sizeof(Events[2]), NULL, 0), STATUS_UNSUCCESSFUL);
    TestGenerate(Handle, 0, FALSE, Events, 2);
    TestGenerate(Handle, KSTEST_EVENT_REMOVE, FALSE, Events, 0);

    /* The handle goes away, and its event with it */
    Second = Open(NULL, (PVOID)KSTEST_REQUEST_DEVICE, sizeof(KSTEST_REQUEST_DEVICE) - sizeof(UNICODE_NULL), STATUS_SUCCESS);
    if (Second)
    {
        ok_status(SendId(Second, IOCTL_KS_ENABLE_EVENT, &TestSet, KSTEST_EVENT_REMOVE, KSEVENT_TYPE_ENABLE, &Events[2], sizeof(Events[2])), STATUS_SUCCESS);
        NtClose(Second);
        ok_status(VALUE_REQUEST(KSPROPERTY_TYPE_GET), STATUS_SUCCESS);
        ok(Value == 2, "The handler was called %I64u times\n", Value);
    }
#undef VALUE_REQUEST

    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, &Events[1], sizeof(Events[1]), NULL, 0), STATUS_SUCCESS);
    for (i = 0; i < RTL_NUMBER_OF(Events); i++)
        CloseHandle(Events[i].EventHandle.Event);
}

START_TEST(KsEventRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    KSEVENTDATA Data;

    if (!Handle)
        return;

    RtlZeroMemory(&Data, sizeof(Data));
    Data.NotificationType = KSEVENTF_EVENT_HANDLE;
    Data.EventHandle.Event = CreateEventW(NULL, FALSE, FALSE, NULL);
#define ENABLE(Buffer) SendId(Handle, IOCTL_KS_ENABLE_EVENT, &TestSet, 0, KSEVENT_TYPE_ENABLE, Buffer, sizeof(Data))
    ok_status(ENABLE(&Data), STATUS_SUCCESS);
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, &Data, sizeof(Data), NULL, 0), STATUS_SUCCESS);

    ok_status(ENABLE(NULL), STATUS_ACCESS_VIOLATION);
    ok_status(ENABLE(NoAccess), STATUS_ACCESS_VIOLATION);
    ok_status(ENABLE(KERNEL_ADDRESS), STATUS_ACCESS_VIOLATION);
#undef ENABLE
    /* only a name, nobody looks behind it */
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, KERNEL_ADDRESS, sizeof(Data), NULL, 0), STATUS_UNSUCCESSFUL);

    TestBadRequest(Handle, IOCTL_KS_ENABLE_EVENT);
    TestSetSupport(Handle, IOCTL_KS_ENABLE_EVENT, &OtherSet);
    TestEventList(Handle);
    CloseHandle(Data.EventHandle.Event);
    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

START_TEST(KsPinRequest)
{
    /* a header, a range of 64 and one of 72 bytes */
    const ULONG Size = sizeof(KSMULTIPLE_ITEM) + 2 * sizeof(KSDATARANGE) + sizeof(ULONGLONG);
    static const ULONG TooSmall[] = { 1, 3, 5, 7, 9, 64, 80, 143 };
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    KSP_PIN Pin;
    union
    {
        KSMULTIPLE_ITEM Item;
        UCHAR Data[256];
        ULONGLONG Alignment;
    } Buffer;
    struct
    {
        KSP_PIN Pin;
        KSMULTIPLE_ITEM Item;
        KSDATARANGE Range[3];
    } Request;
    NTSTATUS Status;
    ULONG i, Result;

    if (!Handle)
        return;

    RtlZeroMemory(&Pin, sizeof(Pin));
    Pin.Property.Set = PinSet;
    Pin.Property.Id = KSPROPERTY_PIN_DATARANGES;
    Pin.Property.Flags = KSPROPERTY_TYPE_GET;

#define PIN(Buffer, Length) Send(Handle, IOCTL_KS_PROPERTY, &Pin, sizeof(Pin), Buffer, Length)
    Status = PIN(NULL, 0);
    ok_eq_hex(Status, STATUS_BUFFER_OVERFLOW);
    ok_eq_ulongptr(Information, (ULONG_PTR)Size);
    Status = PIN(&Buffer, sizeof(ULONG));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Buffer.Item.Size, Size);
    Status = PIN(&Buffer, sizeof(KSMULTIPLE_ITEM));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Buffer.Item.Size, Size);
    ok_eq_ulong(Buffer.Item.Count, 2UL);

    /* the ranges are longer than the buffer in the kernel */
    for (i = 0; i < RTL_NUMBER_OF(TooSmall); i++)
    {
        RtlFillMemory(&Buffer, sizeof(Buffer), 0x55);
        Status = PIN(&Buffer, TooSmall[i]);
        ok(Status == STATUS_BUFFER_TOO_SMALL, "Length %lu: status 0x%lx\n", TooSmall[i], Status);
        ok(Buffer.Data[0] == 0x55 && Buffer.Data[Size - 1] == 0x55, "Length %lu: the buffer has changed\n", TooSmall[i]);
    }

    Status = PIN(&Buffer, Size);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulongptr(Information, (ULONG_PTR)Size);
    ok_eq_hex(Buffer.Data[Size - 1], 0x5a);

    /* no such pin */
    Pin.PinId = 1;
    ok_status(PIN(&Buffer, sizeof(Buffer)), STATUS_INVALID_PARAMETER);
    Pin.PinId = 0x7fffffff;
    ok_status(PIN(&Buffer, sizeof(Buffer)), STATUS_INVALID_PARAMETER);
    Pin.PinId = 0;

    /* the lists give the size of all, as the data ranges do */
    Pin.Property.Id = KSPROPERTY_PIN_INTERFACES;
    Status = PIN(&Buffer, sizeof(Buffer));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Buffer.Item.Size, (ULONG)(sizeof(KSMULTIPLE_ITEM) + sizeof(KSPIN_INTERFACE)));
    ok_eq_ulong(Buffer.Item.Count, 1UL);
#undef PIN

    /* data intersection: the program says how many ranges it has, and how long they are */
    RtlZeroMemory(&Request, sizeof(Request));
    Request.Pin = Pin;
    Request.Pin.Property.Id = KSPROPERTY_PIN_DATAINTERSECTION;
    for (i = 0; i < RTL_NUMBER_OF(Request.Range); i++)
        Request.Range[i].FormatSize = sizeof(KSDATARANGE);
    Request.Item.Count = 3;
    Request.Item.Size = sizeof(Request) - sizeof(Request.Pin);
#define INTERSECT(Buffer, Length) Send(Handle, IOCTL_KS_PROPERTY, &Request, Length, Buffer, sizeof(Result))
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_NO_MATCH);

    /* the result comes from the handler */
    Request.Range[2].SampleSize = KSTEST_SAMPLE_SIZE;
    Result = 0;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_SUCCESS);
    ok_eq_ulongptr(Information, sizeof(Result));
    ok_eq_ulong(Result, (ULONG)KSTEST_SAMPLE_SIZE);
    ok_status(INTERSECT(ReadOnly, sizeof(Request)), STATUS_ACCESS_VIOLATION);

    Request.Range[2].SampleSize = 0;
    Request.Item.Count = 4;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_INVALID_BUFFER_SIZE);
    Request.Item.Count = 0xffffffff;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_INVALID_BUFFER_SIZE);
    Request.Item.Count = 3;
    Request.Item.Size++;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_INVALID_BUFFER_SIZE);
    Request.Item.Size--;
    ok_status(INTERSECT(&Result, sizeof(Request) - sizeof(KSDATARANGE)), STATUS_INVALID_BUFFER_SIZE);
    Request.Range[0].FormatSize = 0;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_INVALID_BUFFER_SIZE);
    Request.Range[0].FormatSize = 0x7ffffff8;
    ok_status(INTERSECT(&Result, sizeof(Request)), STATUS_INVALID_BUFFER_SIZE);
#undef INTERSECT

    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

static
VOID
InitHeaders(
    _Out_ PKSSTREAM_HEADER Headers,
    _In_ PUCHAR Data)
{
    ULONG i;

    RtlZeroMemory(Headers, 2 * sizeof(*Headers));
    for (i = 0; i < 2; i++)
    {
        Headers[i].Size = sizeof(*Headers);
        Headers[i].FrameExtent = 64 + i;
        Headers[i].Data = Data + 128 * i;
    }
}

START_TEST(KsStreamRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    KSSTREAM_HEADER Headers[2];
    UCHAR Data[256];

    if (!Handle)
        return;

#define READ(Length) Send(Handle, IOCTL_KS_READ_STREAM, NULL, 0, Headers, Length)
#define WRITE(Length) Send(Handle, IOCTL_KS_WRITE_STREAM, NULL, 0, Headers, Length)
    InitHeaders(Headers, Data);
    ok_status(READ(sizeof(Headers[0])), STATUS_SUCCESS);
    ok_eq_ulong(Headers[0].DataUsed, 1UL);

    /* an mdl for each of the buffers */
    InitHeaders(Headers, Data);
    ok_status(READ(sizeof(Headers)), STATUS_SUCCESS);
    ok_eq_ulong(Headers[0].DataUsed, 2UL);
    InitHeaders(Headers, Data);
    ok_status(WRITE(sizeof(Headers)), STATUS_SUCCESS);

    /* no whole header */
    InitHeaders(Headers, Data);
    ok_status(READ(0), STATUS_INVALID_BUFFER_SIZE);
    ok_status(READ(8), STATUS_INVALID_BUFFER_SIZE);
    ok_status(READ(sizeof(Headers[0]) + 8), STATUS_INVALID_BUFFER_SIZE);
    Headers[0].Size = 0;
    ok_status(READ(sizeof(Headers)), STATUS_INVALID_BUFFER_SIZE);
    Headers[0].Size = 8;
    ok_status(READ(sizeof(Headers)), STATUS_INVALID_BUFFER_SIZE);
    Headers[0].Size = 0xfffffff8;
    ok_status(READ(sizeof(Headers)), STATUS_INVALID_BUFFER_SIZE);

    /* a format change without a format, that takes no step to the next header */
    InitHeaders(Headers, Data);
    Headers[0].Size = 0;
    Headers[0].FrameExtent = 0;
    Headers[0].OptionsFlags = KSSTREAM_HEADER_OPTIONSF_TYPECHANGED;
    ok_status(WRITE(sizeof(Headers[0])), STATUS_INVALID_BUFFER_SIZE);

    /* a bad buffer, also when the first one is locked already */
    InitHeaders(Headers, Data);
    Headers[0].Data = NoAccess;
    ok_status(READ(sizeof(Headers[0])), STATUS_ACCESS_VIOLATION);
    ok_status(WRITE(sizeof(Headers[0])), STATUS_ACCESS_VIOLATION);
    Headers[0].Data = KERNEL_ADDRESS;
    ok_status(READ(sizeof(Headers[0])), STATUS_ACCESS_VIOLATION);
    InitHeaders(Headers, Data);
    Headers[1].Data = ReadOnly;
    ok_status(READ(sizeof(Headers)), STATUS_ACCESS_VIOLATION);
#undef READ
#undef WRITE
    ok_status(Send(Handle, IOCTL_KS_READ_STREAM, NULL, 0, NULL, sizeof(Headers)), STATUS_ACCESS_VIOLATION);
    ok_status(Send(Handle, IOCTL_KS_READ_STREAM, NULL, 0, KERNEL_ADDRESS, sizeof(Headers)), STATUS_ACCESS_VIOLATION);

    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

/* The allocator and the clock of ks, which any pin can offer */
START_TEST(KsObjectRequest)
{
    static const GUID AllocatorSet = { STATIC_KSPROPSETID_StreamAllocator };
    static const GUID ClockSet = { STATIC_KSPROPSETID_Clock };
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    HANDLE Object;
    WCHAR Name[64];
    KSALLOCATOR_FRAMING Framing;
    KSCLOCK_CREATE Clock;
    KSSTREAMALLOCATOR_STATUS AllocatorStatus;
    KSIDENTIFIER Request;
    const USHORT ClassLength = sizeof(KSSTRING_Allocator);  /* with the backslash instead of the end */

    if (!Handle)
        return;

    RtlZeroMemory(&Framing, sizeof(Framing));
    Framing.PoolType = 1; /* PagedPool */
    Framing.Frames = 2;
    Framing.FrameSize = 256;
    RtlCopyMemory(Name, KSSTRING_Allocator L"\\", ClassLength);
    RtlCopyMemory((PUCHAR)Name + ClassLength, &Framing, sizeof(Framing));
    Object = Open(Handle, Name, ClassLength + sizeof(Framing), STATUS_SUCCESS);
    if (Object)
    {
#define ALLOCATOR(Buffer, Length) \
        SendId(Object, IOCTL_KS_PROPERTY, &AllocatorSet, KSPROPERTY_STREAMALLOCATOR_STATUS, KSPROPERTY_TYPE_GET, Buffer, Length)
        RtlZeroMemory(&AllocatorStatus, sizeof(AllocatorStatus));
        ok_status(ALLOCATOR(&AllocatorStatus, sizeof(AllocatorStatus)), STATUS_SUCCESS);
        ok_eq_ulongptr(Information, sizeof(AllocatorStatus));
        ok_eq_ulong(AllocatorStatus.Framing.FrameSize, 256UL);
        ok_status(ALLOCATOR(&AllocatorStatus, sizeof(ULONG)), STATUS_BUFFER_TOO_SMALL);
        ok_status(ALLOCATOR(ReadOnly, sizeof(AllocatorStatus)), STATUS_ACCESS_VIOLATION);
        ok_status(ALLOCATOR(KERNEL_ADDRESS, sizeof(AllocatorStatus)), STATUS_ACCESS_VIOLATION);
#undef ALLOCATOR
        ok_status(Send(Object, IOCTL_KS_PROPERTY, NULL, sizeof(Request), &AllocatorStatus, sizeof(AllocatorStatus)), STATUS_ACCESS_VIOLATION);
        ok_status(Send(Object, IOCTL_KS_METHOD, NULL, 0, NULL, 0), STATUS_INVALID_DEVICE_REQUEST);
        NtClose(Object);
    }

    /* a pool that nobody has */
    Framing.PoolType = 0x1234;
    RtlCopyMemory((PUCHAR)Name + ClassLength, &Framing, sizeof(Framing));
    Object = Open(Handle, Name, ClassLength + sizeof(Framing), STATUS_INVALID_PARAMETER);
    if (Object)
        NtClose(Object);

    RtlZeroMemory(&Clock, sizeof(Clock));
    RtlCopyMemory(Name, KSSTRING_Clock L"\\", ClassLength);
    RtlCopyMemory((PUCHAR)Name + ClassLength, &Clock, sizeof(Clock));
    Object = Open(Handle, Name, ClassLength + sizeof(Clock), STATUS_SUCCESS);
    if (Object)
    {
        ULONGLONG Time;

        ok_status(SendId(Object, IOCTL_KS_PROPERTY, &ClockSet, KSPROPERTY_CLOCK_TIME, KSPROPERTY_TYPE_GET, &Time, sizeof(Time)), STATUS_SUCCESS);
        ok_eq_ulongptr(Information, sizeof(Time));
        ok_status(SendId(Object, IOCTL_KS_PROPERTY, &ClockSet, KSPROPERTY_CLOCK_TIME, KSPROPERTY_TYPE_GET, &Time, 4), STATUS_BUFFER_TOO_SMALL);
        ok_status(Send(Object, IOCTL_KS_PROPERTY, NULL, sizeof(Request), &Time, sizeof(Time)), STATUS_ACCESS_VIOLATION);
        ok_status(Send(Object, IOCTL_KS_PROPERTY, NULL, 0, &Time, sizeof(Time)), STATUS_INVALID_BUFFER_SIZE);
        ok_status(Send(Object, IOCTL_KS_METHOD, NULL, 0, NULL, 0), STATUS_INVALID_DEVICE_REQUEST);
        NtClose(Object);
    }

    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

#define MS 10000LL

/* ok_eq_ulong would wait twice */
#define ok_wait(Object, Milliseconds, Expected) do                  \
{                                                                   \
    ULONG Wait_ = WaitForSingleObject(Object, Milliseconds);        \
    ok_eq_ulong(Wait_, (ULONG)(Expected));                          \
} while (0)

static const GUID ClockProperties = { STATIC_KSPROPSETID_Clock };

static
VOID
SetClock(
    _In_ HANDLE Device,
    _In_ LONGLONG Time,
    _In_ KSSTATE State)
{
    KSTEST_CLOCK Clock = { Time, State, 0 };

    ok_status(Send(Device, IOCTL_KSTEST_SET_CLOCK, &Clock, sizeof(Clock), NULL, 0), STATUS_SUCCESS);
}

static
LONGLONG
GetClock(
    _In_ HANDLE Clock,
    _In_ ULONG Id)
{
    LONGLONG Time = -1;

    ok_status(SendId(Clock, IOCTL_KS_PROPERTY, &ClockProperties, Id, KSPROPERTY_TYPE_GET, &Time, sizeof(Time)), STATUS_SUCCESS);
    return Time;
}

static
HANDLE
OpenClock(
    _In_ HANDLE Device)
{
    WCHAR Name[64];
    KSCLOCK_CREATE Create = { 0 };
    const USHORT ClassLength = sizeof(KSSTRING_Clock);

    RtlCopyMemory(Name, KSSTRING_Clock L"\\", ClassLength);
    RtlCopyMemory((PUCHAR)Name + ClassLength, &Create, sizeof(Create));
    return Open(Device, Name, ClassLength + sizeof(Create), STATUS_SUCCESS);
}

static
NTSTATUS
AddMark(
    _In_ HANDLE Clock,
    _Out_ PKSEVENT_TIME_INTERVAL Data,
    _In_ HANDLE Object,
    _In_ LONGLONG Time,
    _In_ LONGLONG Interval)
{
    static const GUID ClockEvents = { STATIC_KSEVENTSETID_Clock };

    RtlZeroMemory(Data, sizeof(*Data));
    Data->TimeBase = Time;
    Data->Interval = Interval;
    if (Interval == 0)
    {
        Data->EventData.NotificationType = KSEVENTF_EVENT_HANDLE;
        Data->EventData.EventHandle.Event = Object;
        return SendId(Clock, IOCTL_KS_ENABLE_EVENT, &ClockEvents, KSEVENT_CLOCK_POSITION_MARK, KSEVENT_TYPE_ENABLE,
                      Data, sizeof(KSEVENT_TIME_MARK));
    }
    Data->EventData.NotificationType = KSEVENTF_SEMAPHORE_HANDLE;
    Data->EventData.SemaphoreHandle.Semaphore = Object;
    Data->EventData.SemaphoreHandle.Adjustment = 1;
    return SendId(Clock, IOCTL_KS_ENABLE_EVENT, &ClockEvents, KSEVENT_CLOCK_INTERVAL_MARK, KSEVENT_TYPE_ENABLE,
                  Data, sizeof(*Data));
}

/* The time of a default clock, and its events */
START_TEST(KsClockRequest)
{
    HANDLE Device = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    HANDLE Clock, Second, Event, SecondEvent, Semaphore;
    KSEVENT_TIME_INTERVAL Mark, SecondMark, IntervalMark;
    KSCORRELATED_TIME Correlated, Later;
    LONGLONG Time, Physical;
    KSRESOLUTION Resolution;
    ULONG State = MAXULONG, Count;

    if (!Device)
        return;

    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    SecondEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    Semaphore = CreateSemaphoreW(NULL, 0, 1000, NULL);
    Clock = OpenClock(Device);
    Second = OpenClock(Device);
    if (!Clock || !Second)
        goto Done;

    /* It starts at 0, and stands still */
    ok(GetClock(Clock, KSPROPERTY_CLOCK_TIME) == 0, "The time is not 0\n");
    Physical = GetClock(Clock, KSPROPERTY_CLOCK_PHYSICALTIME);
    Sleep(50);
    ok(GetClock(Clock, KSPROPERTY_CLOCK_TIME) == 0, "The stopped clock runs\n");
    Time = GetClock(Clock, KSPROPERTY_CLOCK_PHYSICALTIME) - Physical;
    ok(Time >= 30 * MS && Time < 5000 * MS, "50 ms are %ld us\n", (LONG)(Time / 10));

    ok_status(SendId(Clock, IOCTL_KS_PROPERTY, &ClockProperties, KSPROPERTY_CLOCK_STATE, KSPROPERTY_TYPE_GET, &State, sizeof(State)), STATUS_SUCCESS);
    ok_eq_ulong(State, (ULONG)KSSTATE_STOP);
    Resolution.Granularity = Resolution.Error = 0;
    ok_status(SendId(Clock, IOCTL_KS_PROPERTY, &ClockProperties, KSPROPERTY_CLOCK_RESOLUTION, KSPROPERTY_TYPE_GET, &Resolution, sizeof(Resolution)), STATUS_SUCCESS);
    ok(Resolution.Granularity > 0, "No granularity\n");

    /* Nothing happens while it stands still */
    ok_status(AddMark(Clock, &Mark, Event, 1100 * MS, 0), STATUS_SUCCESS);
    ok_status(AddMark(Second, &SecondMark, SecondEvent, 1200 * MS, 0), STATUS_SUCCESS);
    ok_status(AddMark(Clock, &IntervalMark, Semaphore, 1000 * MS, 50 * MS), STATUS_SUCCESS);
    ok_status(AddMark(Clock, &IntervalMark, Semaphore, 1000 * MS, -1), STATUS_INVALID_PARAMETER);
    ok_wait(Event, 100, WAIT_TIMEOUT);

    /* Now it runs */
    SetClock(Device, 1000 * MS, KSSTATE_PAUSE);
    ok(GetClock(Clock, KSPROPERTY_CLOCK_TIME) == 1000 * MS, "Wrong time\n");
    SetClock(Device, -1, KSSTATE_RUN);
    ok_wait(Event, 5000, WAIT_OBJECT_0);
    Time = GetClock(Clock, KSPROPERTY_CLOCK_TIME);
    ok(Time >= 1100 * MS && Time < 6000 * MS, "The event came at %ld us\n", (LONG)(Time / 10));

    /* Closing one client keeps the events of the other */
    NtClose(Clock);
    Clock = NULL;
    ok_wait(SecondEvent, 5000, WAIT_OBJECT_0);
    Time = GetClock(Second, KSPROPERTY_CLOCK_TIME);
    ok(Time >= 1200 * MS && Time < 11000 * MS, "The event came at %ld us\n", (LONG)(Time / 10));

    /* 1000, 1050 and 1100 ms at the most, late ones come only once */
    for (Count = 0; WaitForSingleObject(Semaphore, 0) == WAIT_OBJECT_0; Count++);
    ok(Count >= 1, "No event of the interval\n");
    ok_wait(Semaphore, 150, WAIT_TIMEOUT);

    /* Each interval comes, until the event is disabled */
    ok_status(AddMark(Second, &IntervalMark, Semaphore, 0, 30 * MS), STATUS_SUCCESS);
    for (Count = 0; Count < 5; Count++)
        ok_wait(Semaphore, 5000, WAIT_OBJECT_0);
    ok_status(Send(Second, IOCTL_KS_DISABLE_EVENT, &IntervalMark, sizeof(KSEVENTDATA), NULL, 0), STATUS_SUCCESS);
    while (WaitForSingleObject(Semaphore, 0) == WAIT_OBJECT_0);
    ok_wait(Semaphore, 150, WAIT_TIMEOUT);

    /* Both times belong together */
    ok_status(SendId(Second, IOCTL_KS_PROPERTY, &ClockProperties, KSPROPERTY_CLOCK_CORRELATEDTIME, KSPROPERTY_TYPE_GET, &Correlated, sizeof(Correlated)), STATUS_SUCCESS);
    Sleep(100);
    ok_status(SendId(Second, IOCTL_KS_PROPERTY, &ClockProperties, KSPROPERTY_CLOCK_CORRELATEDTIME, KSPROPERTY_TYPE_GET, &Later, sizeof(Later)), STATUS_SUCCESS);
    Time = (Later.Time - Correlated.Time) - (Later.SystemTime - Correlated.SystemTime);
    ok(Later.Time > Correlated.Time && Time > -40 * MS && Time < 40 * MS, "They differ by %ld us\n", (LONG)(Time / 10));

    /* It stops where it is, and goes on from there */
    SetClock(Device, -1, KSSTATE_PAUSE);
    Time = GetClock(Second, KSPROPERTY_CLOCK_TIME);
    Sleep(50);
    ok(GetClock(Second, KSPROPERTY_CLOCK_TIME) == Time, "The paused clock runs\n");
    SetClock(Device, 0, KSSTATE_STOP);
    ok(GetClock(Second, KSPROPERTY_CLOCK_TIME) == 0, "The time is not 0\n");

    /* An event is left when the client closes */
    ok_status(AddMark(Second, &SecondMark, SecondEvent, 20 * MS, 0), STATUS_SUCCESS);
    SetClock(Device, -1, KSSTATE_RUN);

Done:
    if (Clock)
        NtClose(Clock);
    if (Second)
        NtClose(Second);
    CloseHandle(Event);
    CloseHandle(SecondEvent);
    CloseHandle(Semaphore);
    CloseDevice(Device, IOCTL_TEST_REQUEST_DEVICE);
}

/* The security of an object of ks */
START_TEST(KsSecurityRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_REQUEST_DEVICE, KSTEST_REQUEST_DEVICE);
    HANDLE Object;
    WCHAR Name[] = L"Object";
    ULONG Buffer[32], Length = 0;
    PSECURITY_DESCRIPTOR Descriptor = (PSECURITY_DESCRIPTOR)Buffer;
    PACL Dacl = NULL;
    BOOL Present, Defaulted;

    if (!Handle)
        return;

    /* with a name, or the I/O manager does not ask the driver */
    Object = Open(Handle, Name, sizeof(Name) - sizeof(UNICODE_NULL), STATUS_SUCCESS);
    if (Object)
    {
#define QUERY(Buffer, Size) NtQuerySecurityObject(Object, DACL_SECURITY_INFORMATION, Buffer, Size, &Length)
        ok_status(QUERY(NULL, 0), STATUS_BUFFER_TOO_SMALL);
        ok(Length >= sizeof(SECURITY_DESCRIPTOR_RELATIVE) && Length <= sizeof(Buffer), "Length %lu\n", Length);
        ok_status(QUERY(Descriptor, sizeof(Buffer)), STATUS_SUCCESS);
        ok(GetSecurityDescriptorDacl(Descriptor, &Present, &Dacl, &Defaulted), "Error %lu\n", GetLastError());
        ok(Present && !Dacl, "Present %d Dacl %p\n", Present, Dacl);
        ok_status(QUERY((PSECURITY_DESCRIPTOR)NoAccess, 4096), STATUS_ACCESS_VIOLATION);
        ok_status(QUERY((PSECURITY_DESCRIPTOR)ReadOnly, 4096), STATUS_ACCESS_VIOLATION);
        ok_status(QUERY((PSECURITY_DESCRIPTOR)KERNEL_ADDRESS, 4096), STATUS_ACCESS_VIOLATION);
#undef QUERY
        NtClose(Object);
    }
    CloseDevice(Handle, IOCTL_TEST_REQUEST_DEVICE);
}

/* What the filter of an AVStream driver does itself */
START_TEST(KsFilterRequest)
{
    HANDLE Handle = OpenDevice(IOCTL_TEST_FILTER_DEVICE, KSTEST_FILTER);
    static const ULONG PinIds[] = { KSPROPERTY_PIN_CINSTANCES, KSPROPERTY_PIN_DATAFLOW, KSPROPERTY_PIN_DATAINTERSECTION };
    struct
    {
        KSP_PIN Pin;
        KSMULTIPLE_ITEM Item;
        KSDATARANGE Range;
        ULONGLONG Extra;
    } Request;
    KSP_NODE Node;
    ULONG Value[16], PinCount;
    NTSTATUS Status;
    ULONG i;

    if (!Handle)
        return;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Pin.Property.Set = PinSet;
    Request.Pin.Property.Id = KSPROPERTY_PIN_CTYPES;
    Request.Pin.Property.Flags = KSPROPERTY_TYPE_GET;
    Value[0] = 0;
    ok_status(Send(Handle, IOCTL_KS_PROPERTY, &Request, sizeof(Request.Pin), Value, sizeof(Value)), STATUS_SUCCESS);
    PinCount = Value[0];
    ok(PinCount != 0 && PinCount < 100, "%lu pins\n", PinCount);

    /* pins that the filter does not have */
    Request.Item.Count = 1;
    Request.Item.Size = sizeof(Request) - sizeof(Request.Pin);
    Request.Range.FormatSize = sizeof(KSDATARANGE);
    for (i = 0; i < RTL_NUMBER_OF(PinIds); i++)
    {
        Request.Pin.Property.Id = PinIds[i];
        Request.Pin.PinId = PinCount;
        Status = Send(Handle, IOCTL_KS_PROPERTY, &Request, sizeof(Request), Value, sizeof(Value));
        ok(Status == STATUS_INVALID_PARAMETER, "Property %lu, pin %lu: status 0x%lx\n", PinIds[i], PinCount, Status);
        Request.Pin.PinId = 0x7fffffff;
        Status = Send(Handle, IOCTL_KS_PROPERTY, &Request, sizeof(Request), Value, sizeof(Value));
        ok(Status == STATUS_INVALID_PARAMETER, "Property %lu, pin 0x7fffffff: status 0x%lx\n", PinIds[i], Status);
    }

    /* the same with nodes */
    RtlZeroMemory(&Node, sizeof(Node));
    Node.Property.Set = TestSet;
    Node.Property.Flags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY;
    Node.NodeId = 0x7fffffff;
    ok_status(Send(Handle, IOCTL_KS_PROPERTY, &Node, sizeof(Node), Value, sizeof(Value)), STATUS_INVALID_PARAMETER);
    ok_status(Send(Handle, IOCTL_KS_PROPERTY, &Node, sizeof(Node.Property), Value, sizeof(Value)), STATUS_INVALID_BUFFER_SIZE);

    ok_status(Send(Handle, IOCTL_KS_PROPERTY, NULL, sizeof(Node), Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(Send(Handle, IOCTL_KS_PROPERTY, NULL, 0, Value, sizeof(Value)), STATUS_INVALID_BUFFER_SIZE);
    ok_status(Send(Handle, IOCTL_KS_METHOD, KERNEL_ADDRESS, sizeof(Node), Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);
    ok_status(Send(Handle, IOCTL_KS_ENABLE_EVENT, NULL, sizeof(Node), Value, sizeof(Value)), STATUS_ACCESS_VIOLATION);

    /* all events of this handle */
    ok_status(Send(Handle, IOCTL_KS_DISABLE_EVENT, NULL, 0, NULL, 0), STATUS_SUCCESS);

    /* not for a filter */
    ok_status(Send(Handle, IOCTL_KS_RESET_STATE, NULL, 0, NULL, 0), STATUS_INVALID_DEVICE_REQUEST);
    ok_status(Send(Handle, IOCTL_KS_READ_STREAM, NULL, 0, NULL, 0), STATUS_INVALID_DEVICE_REQUEST);

    CloseDevice(Handle, IOCTL_TEST_FILTER_DEVICE);
}
