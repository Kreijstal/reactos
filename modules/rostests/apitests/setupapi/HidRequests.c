/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the requests that programs send to HID, keyboard and mouse devices
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>

/* hidclass.h is only for drivers */
#define IOCTL_GET_NUM_DEVICE_INPUT_BUFFERS  CTL_CODE(FILE_DEVICE_KEYBOARD, 104, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS  CTL_CODE(FILE_DEVICE_KEYBOARD, 105, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* No device has this one */
#define IOCTL_UNKNOWN   CTL_CODE(FILE_DEVICE_KEYBOARD, 0xABC, METHOD_BUFFERED, FILE_ANY_ACCESS)

static
VOID
Test_Strings(
    _In_ HANDLE Device)
{
    WCHAR Buffer[128], Tiny[1];
    BOOLEAN Ret;
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        static const PCSTR Names[] = { "Manufacturer", "Product", "Serial" };

        memset(Buffer, 0xCC, sizeof(Buffer));
        Ret = i == 0 ? HidD_GetManufacturerString(Device, Buffer, sizeof(Buffer)) :
              i == 1 ? HidD_GetProductString(Device, Buffer, sizeof(Buffer)) :
                       HidD_GetSerialNumberString(Device, Buffer, sizeof(Buffer));
        if (!Ret)
        {
            /* Not every device has all of them */
            trace("%s: error %lu\n", Names[i], GetLastError());
            continue;
        }

        Buffer[_countof(Buffer) - 1] = UNICODE_NULL;
        trace("%s: '%S'\n", Names[i], Buffer);
        ok(Buffer[0] != 0xCCCC, "%s: nothing was stored\n", Names[i]);
        ok(wcslen(Buffer) < _countof(Buffer) - 1, "%s: no terminator\n", Names[i]);

        /* There is no room for the terminator */
        Tiny[0] = 0xCCCC;
        Ret = i == 0 ? HidD_GetManufacturerString(Device, Tiny, sizeof(Tiny)) :
              i == 1 ? HidD_GetProductString(Device, Tiny, sizeof(Tiny)) :
                       HidD_GetSerialNumberString(Device, Tiny, sizeof(Tiny));
        ok(!Ret || !Buffer[0], "%s: fits into one character\n", Names[i]);
    }

    /* Number 0 is the list of languages, no string */
    Ret = HidD_GetIndexedString(Device, 0, Buffer, sizeof(Buffer));
    ok(!Ret, "String 0 exists\n");
    Ret = HidD_GetIndexedString(Device, 250, Buffer, sizeof(Buffer));
    ok(!Ret, "String 250 exists\n");
    Ret = HidD_GetIndexedString(Device, 1, Buffer, 0);
    ok(!Ret, "No buffer is accepted\n");
}

/* The smallest ID that has a report of the type, or -1 */
static
LONG
FindReportId(
    _In_ HIDP_REPORT_TYPE Type,
    _In_ PHIDP_PREPARSED_DATA Data,
    _In_ PHIDP_CAPS Caps,
    _Out_writes_(256) PBOOLEAN Used)
{
    HIDP_VALUE_CAPS Values[32];
    HIDP_BUTTON_CAPS Buttons[32];
    USHORT Count, i;
    LONG Id;

    memset(Used, 0, 256);

    Count = _countof(Values);
    if (HidP_GetValueCaps(Type, Values, &Count, Data) == HIDP_STATUS_SUCCESS)
    {
        for (i = 0; i < Count; i++)
            Used[Values[i].ReportID] = TRUE;
    }
    Count = _countof(Buttons);
    if (HidP_GetButtonCaps(Type, Buttons, &Count, Data) == HIDP_STATUS_SUCCESS)
    {
        for (i = 0; i < Count; i++)
            Used[Buttons[i].ReportID] = TRUE;
    }

    for (Id = 0; Id < 256; Id++)
    {
        if (Used[Id])
            return Id;
    }
    return -1;
}

static
VOID
Test_Reports(
    _In_ HANDLE Device,
    _In_ PHIDP_PREPARSED_DATA Data,
    _In_ PHIDP_CAPS Caps)
{
    static const struct
    {
        PCSTR Name;
        HIDP_REPORT_TYPE Type;
        BOOLEAN Set;
        BOOLEAN (WINAPI *Function)(HANDLE, PVOID, ULONG);
    } Tests[] =
    {
        { "GetInputReport", HidP_Input, FALSE, HidD_GetInputReport },
        { "SetOutputReport", HidP_Output, TRUE, HidD_SetOutputReport },
        { "GetFeature", HidP_Feature, FALSE, HidD_GetFeature },
        { "SetFeature", HidP_Feature, TRUE, HidD_SetFeature },
    };
    BOOLEAN Used[256], Ret;
    UCHAR Buffer[1024];
    ULONG Length, i, Free;
    LONG Id;

    for (i = 0; i < _countof(Tests); i++)
    {
        Length = Tests[i].Type == HidP_Input ? Caps->InputReportByteLength :
                 Tests[i].Type == HidP_Output ? Caps->OutputReportByteLength :
                                                Caps->FeatureReportByteLength;
        Id = FindReportId(Tests[i].Type, Data, Caps, Used);
        ok((Id != -1) == (Length != 0), "%s: ID %ld, length %lu\n", Tests[i].Name, Id, Length);

        /* No buffer at all */
        SetLastError(0xdeadbeef);
        memset(Buffer, 0, sizeof(Buffer));
        Ret = Tests[i].Function(Device, Buffer, 0);
        ok(!Ret, "%s: succeeded without a buffer\n", Tests[i].Name);
        ok(GetLastError() == ERROR_INVALID_USER_BUFFER, "%s: error %lu without a buffer\n",
           Tests[i].Name, GetLastError());

        /* An ID that the device does not have */
        for (Free = 255; Used[Free]; Free--)
            ;
        SetLastError(0xdeadbeef);
        memset(Buffer, 0, sizeof(Buffer));
        Buffer[0] = (UCHAR)Free;
        Ret = Tests[i].Function(Device, Buffer, sizeof(Buffer));
        ok(!Ret, "%s: succeeded with the ID %lu\n", Tests[i].Name, Free);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "%s: error %lu with the ID %lu\n",
           Tests[i].Name, GetLastError(), Free);

        if (Id == -1 || Length > sizeof(Buffer))
            continue;

        /* One byte is never enough, it is the ID */
        SetLastError(0xdeadbeef);
        memset(Buffer, 0, sizeof(Buffer));
        Buffer[0] = (UCHAR)Id;
        Ret = Tests[i].Function(Device, Buffer, 1);
        ok(!Ret, "%s: succeeded with one byte\n", Tests[i].Name);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "%s: error %lu with one byte\n",
           Tests[i].Name, GetLastError());

        /* This could change a real device, so do it only for the lamps of a keyboard, all off */
        if (Tests[i].Set && Caps->UsagePage != HID_USAGE_PAGE_GENERIC)
            continue;

        SetLastError(0xdeadbeef);
        memset(Buffer, 0, sizeof(Buffer));
        Buffer[0] = (UCHAR)Id;
        Ret = Tests[i].Function(Device, Buffer, Length);
        trace("%s: ID %ld, length %lu: %d, error %lu\n", Tests[i].Name, Id, Length, Ret, GetLastError());
        if (Tests[i].Type != HidP_Feature)
            ok(Ret, "%s: error %lu\n", Tests[i].Name, GetLastError());
        ok(GetLastError() != ERROR_INVALID_FUNCTION && GetLastError() != ERROR_NOT_SUPPORTED &&
           GetLastError() != ERROR_INVALID_PARAMETER,
           "%s: the request did not get to the device, error %lu\n", Tests[i].Name, GetLastError());
    }
}

static
VOID
Test_InputBuffers(
    _In_ HANDLE Device)
{
    ULONG Count = 0, Returned;
    BOOLEAN Ret;

    Ret = HidD_GetNumInputBuffers(Device, &Count);
    ok(Ret, "Error %lu\n", GetLastError());
    ok(Count == 32, "%lu buffers\n", Count);

    ok(!HidD_SetNumInputBuffers(Device, 1), "One buffer is accepted\n");
    ok(!HidD_SetNumInputBuffers(Device, 513), "513 buffers are accepted\n");
    ok(HidD_SetNumInputBuffers(Device, 16), "Error %lu\n", GetLastError());

    Count = 0;
    Ret = HidD_GetNumInputBuffers(Device, &Count);
    ok(Ret, "Error %lu\n", GetLastError());
    ok(Count == 16, "%lu buffers\n", Count);

    Ret = DeviceIoControl(Device, IOCTL_GET_NUM_DEVICE_INPUT_BUFFERS, NULL, 0, &Count, 1, &Returned, NULL) != 0;
    ok(!Ret, "One byte is enough for the number\n");
    Ret = DeviceIoControl(Device, IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS, &Count, 1, NULL, 0, &Returned, NULL) != 0;
    ok(!Ret, "One byte is enough to set the number\n");

    Ret = HidD_FlushQueue(Device);
    ok(Ret, "Error %lu\n", GetLastError());
}

static
VOID
Test_HidDevice(
    _In_ HANDLE Device)
{
    PHIDP_PREPARSED_DATA Data;
    UCHAR Buffer[64];
    DWORD Returned;
    HIDP_CAPS Caps;
    BOOL Ret;

    SetLastError(0xdeadbeef);
    Ret = DeviceIoControl(Device, IOCTL_UNKNOWN, NULL, 0, Buffer, sizeof(Buffer), &Returned, NULL);
    ok(!Ret, "The unknown request succeeded\n");

    /* QEMU and most real devices have none, but asking is allowed */
    Ret = HidD_GetPhysicalDescriptor(Device, Buffer, sizeof(Buffer));
    trace("GetPhysicalDescriptor: %d, error %lu\n", Ret, GetLastError());
    Ret = HidD_GetPhysicalDescriptor(Device, Buffer, 0);
    ok(!Ret, "The physical descriptor needs no buffer\n");

    Test_Strings(Device);
    Test_InputBuffers(Device);

    Ret = HidD_GetPreparsedData(Device, &Data);
    ok(Ret, "Error %lu\n", GetLastError());
    if (!Ret)
        return;

    ok(HidP_GetCaps(Data, &Caps) == HIDP_STATUS_SUCCESS, "HidP_GetCaps failed\n");
    trace("Usage %x/%x, reports %u/%u/%u\n", Caps.UsagePage, Caps.Usage, Caps.InputReportByteLength,
          Caps.OutputReportByteLength, Caps.FeatureReportByteLength);
    Test_Reports(Device, Data, &Caps);
    HidD_FreePreparsedData(Data);
}

static
ULONG
Test_HidDevices(VOID)
{
    union
    {
        SP_DEVICE_INTERFACE_DETAIL_DATA_W Detail;
        UCHAR Space[1024];
    } Path;
    SP_DEVICE_INTERFACE_DATA Interface;
    ULONG Index, Tested = 0;
    HDEVINFO InfoSet;
    HANDLE Device;
    GUID Guid;

    HidD_GetHidGuid(&Guid);
    InfoSet = SetupDiGetClassDevsW(&Guid, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    ok(InfoSet != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    if (InfoSet == INVALID_HANDLE_VALUE)
        return 0;

    Interface.cbSize = sizeof(Interface);
    for (Index = 0; SetupDiEnumDeviceInterfaces(InfoSet, NULL, &Guid, Index, &Interface); Index++)
    {
        Path.Detail.cbSize = sizeof(Path.Detail);
        if (!SetupDiGetDeviceInterfaceDetailW(InfoSet, &Interface, &Path.Detail, sizeof(Path), NULL, NULL))
        {
            ok(FALSE, "Interface %lu: error %lu\n", Index, GetLastError());
            continue;
        }

        /* Keyboards and mice can only be opened without read and write access on Windows */
        Device = CreateFileW(Path.Detail.DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (Device == INVALID_HANDLE_VALUE)
        {
            trace("%S: error %lu\n", Path.Detail.DevicePath, GetLastError());
            continue;
        }

        trace("%S\n", Path.Detail.DevicePath);
        Test_HidDevice(Device);
        CloseHandle(Device);
        Tested++;
    }

    SetupDiDestroyDeviceInfoList(InfoSet);
    return Tested;
}

/* The class drivers get requests of programs with enough rights */
static
ULONG
Test_ClassDevice(
    _In_ PCWSTR Name)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING DeviceName;
    UCHAR Buffer[64];
    NTSTATUS Status;
    HANDLE Device;

    RtlInitUnicodeString(&DeviceName, Name);
    InitializeObjectAttributes(&ObjectAttributes, &DeviceName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&Device,
                        FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        trace("%S: status 0x%lx\n", Name, Status);
        return 0;
    }

    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatusBlock, IOCTL_UNKNOWN,
                                   NULL, 0, Buffer, sizeof(Buffer));
    ok(!NT_SUCCESS(Status), "%S: status 0x%lx\n", Name, Status);
    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &IoStatusBlock, IOCTL_DISK_GET_DRIVE_GEOMETRY,
                                   NULL, 0, Buffer, sizeof(Buffer));
    ok(!NT_SUCCESS(Status), "%S: status 0x%lx\n", Name, Status);

    NtClose(Device);
    return 1;
}

START_TEST(HidRequests)
{
    static const PCWSTR Names[] =
    {
        L"\\Device\\KeyboardClass0",
        L"\\Device\\KeyboardClass1",
        L"\\Device\\PointerClass0",
        L"\\Device\\PointerClass1",
    };
    ULONG Tested = 0, i;

    for (i = 0; i < _countof(Names); i++)
        Tested += Test_ClassDevice(Names[i]);
    if (!Tested)
        skip("No keyboard or mouse can be opened\n");

    if (!Test_HidDevices())
        skip("There is no HID device\n");
}
