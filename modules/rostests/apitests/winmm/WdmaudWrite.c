/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test stream writes that wdmaud refuses
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <setupapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <interface.h>

static HANDLE OpenWdmaud(void)
{
    static const GUID Category = {STATIC_KSCATEGORY_WDMAUD};
    WCHAR Buffer[MAX_PATH + 16];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W Detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)Buffer;
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    HANDLE Handle = INVALID_HANDLE_VALUE;
    HDEVINFO Info;

    Info = SetupDiGetClassDevsW(&Category, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (Info == INVALID_HANDLE_VALUE)
        return Handle;
    Detail->cbSize = sizeof(*Detail);
    if (SetupDiEnumDeviceInterfaces(Info, NULL, &Category, 0, &Interface) &&
        SetupDiGetDeviceInterfaceDetailW(Info, &Interface, Detail, sizeof(Buffer), NULL, NULL))
    {
        Detail->DevicePath[1] = L'\\';
        Handle = CreateFileW(Detail->DevicePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED, NULL);
    }
    SetupDiDestroyDeviceInfoList(Info);
    return Handle;
}

/* A write that fails at once must complete once: a second completion releases the
 * event and the file once more than the write referenced them */
START_TEST(WdmaudWrite)
{
    static BYTE Data[4096];
    WDMAUD_DEVICE_INFO Info;
    OVERLAPPED Overlapped;
    DWORD Transferred, Index;
    HANDLE Handle;
    BOOL Result;

    Handle = OpenWdmaud();
    if (Handle == INVALID_HANDLE_VALUE)
    {
        skip("No wdmaud device\n");
        return;
    }

    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (Index = 0; Index < 10; Index++)
    {
        ZeroMemory(&Info, sizeof(Info));
        Info.Header.Size = sizeof(Info);
        Info.Header.Data = Data;
        Info.Header.FrameExtent = sizeof(Data);
        Info.Header.DataUsed = sizeof(Data);
        Info.Header.PresentationTime.Numerator = 1;
        Info.Header.PresentationTime.Denominator = 1;
        Info.DeviceType = WAVE_OUT_DEVICE_TYPE;
        Info.hDevice = ULongToHandle(0x00FFFFF0);

        SetLastError(0xdeadbeef);
        Result = WriteFile(Handle, &Info, sizeof(Info), &Transferred, &Overlapped);
        ok(!Result && GetLastError() == ERROR_INVALID_HANDLE, "%lu: WriteFile returned %d, error %lu\n",
           Index, Result, GetLastError());
    }

    ok(SetEvent(Overlapped.hEvent), "SetEvent failed with %lu\n", GetLastError());
    ok(CloseHandle(Overlapped.hEvent), "Closing the event failed with %lu\n", GetLastError());
    ok(CloseHandle(Handle), "Closing the device failed with %lu\n", GetLastError());
}
