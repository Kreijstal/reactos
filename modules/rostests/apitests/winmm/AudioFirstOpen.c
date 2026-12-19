/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that concurrent opens of the WDM audio device all see its devices
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <interface.h>

#define OPENERS 8

static WCHAR WdmAudPath[MAX_PATH];
static HANDLE StartEvent;

static BOOL FindWdmAud(void)
{
    static const GUID Category = {STATIC_KSCATEGORY_WDMAUD};
    BYTE Buffer[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * sizeof(WCHAR)];
    SP_DEVICE_INTERFACE_DETAIL_DATA_W *Detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)Buffer;
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    HDEVINFO DevInfo;
    BOOL Found;

    DevInfo = SetupDiGetClassDevsW(&Category, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (DevInfo == INVALID_HANDLE_VALUE)
        return FALSE;
    Detail->cbSize = sizeof(*Detail);
    Found = SetupDiEnumDeviceInterfaces(DevInfo, NULL, &Category, 0, &Interface) &&
            SetupDiGetDeviceInterfaceDetailW(DevInfo, &Interface, Detail, sizeof(Buffer), NULL, NULL);
    if (Found)
        lstrcpynW(WdmAudPath, Detail->DevicePath, ARRAYSIZE(WdmAudPath));
    SetupDiDestroyDeviceInfoList(DevInfo);
    return Found;
}

/* Open the device and count its wave out devices; ~0 if that failed */
static ULONG CountWaveOut(void)
{
    WDMAUD_DEVICE_INFO Info;
    DWORD Returned;
    HANDLE Device;
    ULONG Count = ~0UL;

    Device = CreateFileW(WdmAudPath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return Count;
    ZeroMemory(&Info, sizeof(Info));
    Info.DeviceType = WAVE_OUT_DEVICE_TYPE;
    if (DeviceIoControl(Device, IOCTL_GETNUMDEVS_TYPE, &Info, sizeof(Info), &Info, sizeof(Info), &Returned, NULL))
        Count = Info.DeviceCount;
    CloseHandle(Device);
    return Count;
}

static DWORD WINAPI Opener(PVOID Context)
{
    WaitForSingleObject(StartEvent, INFINITE);
    *(ULONG *)Context = CountWaveOut();
    return 0;
}

START_TEST(AudioFirstOpen)
{
    ULONG Counts[OPENERS], Settled;
    HANDLE Threads[OPENERS];
    ULONG i;

    if (waveOutGetNumDevs() == 0)
    {
        skip("No wave output device\n");
        return;
    }
    if (!FindWdmAud())
    {
        skip("No WDM audio device interface\n");
        return;
    }

    /*
     * The first open initializes the driver. If this test is the first
     * client since boot, all of these race to do it.
     */
    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < OPENERS; i++)
        Threads[i] = CreateThread(NULL, 0, Opener, &Counts[i], 0, NULL);
    SetEvent(StartEvent);
    WaitForMultipleObjects(OPENERS, Threads, TRUE, INFINITE);
    for (i = 0; i < OPENERS; i++)
        CloseHandle(Threads[i]);
    CloseHandle(StartEvent);

    /* Let the driver's device rescan run, then ask once more */
    Sleep(2500);
    Settled = CountWaveOut();
    ok(Settled != ~0UL && Settled > 0, "Settled wave out count is %lu\n", Settled);

    for (i = 0; i < OPENERS; i++)
        ok(Counts[i] == Settled, "Opener %lu saw %lu wave out devices, expected %lu\n", i, Counts[i], Settled);
}
