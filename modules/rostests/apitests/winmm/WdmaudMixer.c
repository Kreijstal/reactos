/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the mixer requests of wdmaud: change events and bad parameters
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <mmddk.h>
#include <setupapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <interface.h>

static HANDLE Device;
static ULONG Mixer;
static MIXERCONTROLW Volume;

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

static BOOL Request(DWORD Code, PWDMAUD_DEVICE_INFO Info)
{
    OVERLAPPED Overlapped;
    DWORD Size;
    BOOL Ret;

    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    Info->DeviceType = MIXER_DEVICE_TYPE;
    Ret = DeviceIoControl(Device, Code, Info, sizeof(*Info), Info, sizeof(*Info), &Size, &Overlapped);
    if (!Ret && GetLastError() == ERROR_IO_PENDING)
        Ret = GetOverlappedResult(Device, &Overlapped, &Size, TRUE);
    CloseHandle(Overlapped.hEvent);
    return Ret;
}

static BOOL GetControls(ULONG LineId, ULONG Count, PVOID Buffer)
{
    WDMAUD_DEVICE_INFO Info;

    ZeroMemory(&Info, sizeof(Info));
    Info.DeviceIndex = Mixer;
    Info.Flags = MIXER_GETLINECONTROLSF_ONEBYTYPE;
    Info.u.MixControls.cbStruct = sizeof(Info.u.MixControls);
    Info.u.MixControls.dwLineID = LineId;
    Info.u.MixControls.dwControlType = MIXERCONTROL_CONTROLTYPE_VOLUME;
    Info.u.MixControls.cControls = Count;
    Info.u.MixControls.cbmxctrl = sizeof(MIXERCONTROLW);
    Info.u.MixControls.pamxctrl = Buffer;
    return Request(IOCTL_GETLINECONTROLS, &Info);
}

static BOOL FindVolume(PULONG LineId)
{
    WDMAUD_DEVICE_INFO Info;
    ULONG Count;

    ZeroMemory(&Info, sizeof(Info));
    if (!Request(IOCTL_GETNUMDEVS_TYPE, &Info))
        return FALSE;
    Count = Info.DeviceCount;
    for (Mixer = 0; Mixer < Count; Mixer++)
    {
        ZeroMemory(&Info, sizeof(Info));
        Info.DeviceIndex = Mixer;
        Info.Flags = MIXER_GETLINEINFOF_COMPONENTTYPE;
        Info.u.MixLine.cbStruct = sizeof(Info.u.MixLine);
        Info.u.MixLine.dwComponentType = MIXERLINE_COMPONENTTYPE_DST_SPEAKERS;
        if (!Request(IOCTL_GETLINEINFO, &Info))
            continue;
        *LineId = Info.u.MixLine.dwLineID;
        if (GetControls(*LineId, 1, &Volume))
            return TRUE;
    }
    return FALSE;
}

static BOOL AccessVolume(DWORD Code, ULONG Channels, ULONG Size, PVOID Buffer)
{
    WDMAUD_DEVICE_INFO Info;

    ZeroMemory(&Info, sizeof(Info));
    Info.DeviceIndex = Mixer;
    Info.u.MixDetails.cbStruct = sizeof(Info.u.MixDetails);
    Info.u.MixDetails.dwControlID = Volume.dwControlID;
    Info.u.MixDetails.cChannels = Channels;
    Info.u.MixDetails.cbDetails = Size;
    Info.u.MixDetails.paDetails = Buffer;
    return Request(Code, &Info);
}

static BOOL SetVolume(DWORD Value)
{
    return AccessVolume(IOCTL_SETCONTROLDETAILS, 1, sizeof(Value), &Value);
}

static BOOL OpenMixer(ULONG Index, HANDLE Event, HANDLE *Handle)
{
    WDMAUD_DEVICE_INFO Info;

    ZeroMemory(&Info, sizeof(Info));
    Info.DeviceIndex = Index;
    Info.u.hNotifyEvent = Event;
    if (!Request(IOCTL_OPEN_WDMAUD, &Info))
        return FALSE;
    *Handle = Info.hDevice;
    return TRUE;
}

/* wdmaud.drv does not say which mixer it is */
static BOOL CloseMixer(HANDLE Handle)
{
    WDMAUD_DEVICE_INFO Info;

    ZeroMemory(&Info, sizeof(Info));
    Info.hDevice = Handle;
    return Request(IOCTL_CLOSE_WDMAUD, &Info);
}

static ULONG CountEvents(HANDLE Handle)
{
    WDMAUD_DEVICE_INFO Info;
    ULONG Count;

    for (Count = 0; Count < 100; Count++)
    {
        ZeroMemory(&Info, sizeof(Info));
        Info.hDevice = Handle;
        if (!Request(IOCTL_GET_MIXER_EVENT, &Info))
            break;
        ok(Info.u.MixerEvent.hMixer == Handle, "Event of %p, expected %p\n", Info.u.MixerEvent.hMixer, Handle);
        ok_hex(Info.u.MixerEvent.NotificationType, MM_MIXM_CONTROL_CHANGE);
        ok_hex(Info.u.MixerEvent.Value, Volume.dwControlID);
    }
    return Count;
}

#define IsSet(Event) (WaitForSingleObject(Event, 0) == WAIT_OBJECT_0)

static void TestChannels(void)
{
    DWORD Values[2] = { 0x4000, 0xC000 };
    DWORD Single;

    ok(AccessVolume(IOCTL_SETCONTROLDETAILS, 2, sizeof(DWORD), Values), "Setting two channels failed: %lu\n", GetLastError());
    ZeroMemory(Values, sizeof(Values));
    ok(AccessVolume(IOCTL_GETCONTROLDETAILS, 2, sizeof(DWORD), Values), "Getting two channels failed: %lu\n", GetLastError());
    ok(Values[0] < Values[1], "Got 0x%lx and 0x%lx\n", Values[0], Values[1]);

    /* One value is for all channels */
    ok(SetVolume(0x8000), "Setting the volume failed: %lu\n", GetLastError());
    Values[0] = Values[1] = 0;
    ok(AccessVolume(IOCTL_GETCONTROLDETAILS, 2, sizeof(DWORD), Values), "Getting two channels failed: %lu\n", GetLastError());
    ok(Values[0] > 0x4000 && Values[0] < 0xC000, "Got 0x%lx\n", Values[0]);
    ok(Values[0] == Values[1], "Got 0x%lx and 0x%lx\n", Values[0], Values[1]);

    ok(AccessVolume(IOCTL_GETCONTROLDETAILS, 1, sizeof(Single), &Single), "Getting one channel failed: %lu\n", GetLastError());
    ok(Single == Values[0], "Got 0x%lx, expected 0x%lx\n", Single, Values[0]);
}

static void TestEvents(void)
{
    HANDLE Event[2], Handle[2];
    int i;

    for (i = 0; i < 2; i++)
        Event[i] = CreateEventW(NULL, FALSE, FALSE, NULL);

    /* Every open of the mixer gets the events, not only the first one */
    for (i = 0; i < 3; i++)
    {
        ok(OpenMixer(Mixer, Event[0], &Handle[0]), "Open %d failed: %lu\n", i, GetLastError());
        ok(SetVolume(0x4000 + i * 0x1000), "Open %d: setting the volume failed: %lu\n", i, GetLastError());
        ok(IsSet(Event[0]), "Open %d: the event is not set\n", i);
        ok_int(CountEvents(Handle[0]), 1);

        /* What nobody has asked for is gone after the close */
        ok(SetVolume(0x8000), "Open %d: setting the volume failed: %lu\n", i, GetLastError());
        ok(CloseMixer(Handle[0]), "Close %d failed: %lu\n", i, GetLastError());
        ok(!CloseMixer(Handle[0]), "Close %d worked twice\n", i);
        ResetEvent(Event[0]);
    }

    ok(OpenMixer(Mixer, Event[0], &Handle[0]), "Open failed: %lu\n", GetLastError());
    ok_int(CountEvents(Handle[0]), 0);
    ok(OpenMixer(Mixer, Event[1], &Handle[1]), "Second open failed: %lu\n", GetLastError());
    ok(SetVolume(0x4000), "Setting the volume failed: %lu\n", GetLastError());
    ok(IsSet(Event[0]), "The first event is not set\n");
    ok(IsSet(Event[1]), "The second event is not set\n");
    ok_int(CountEvents(Handle[0]), 2);

    /* One is left open, the event of the other is not used any more */
    ok(CloseMixer(Handle[1]), "Close failed: %lu\n", GetLastError());
    ok(SetVolume(0x8000), "Setting the volume failed: %lu\n", GetLastError());
    ok(IsSet(Event[0]) != IsSet(Event[1]), "Not exactly one event is set\n");
    ok_int(CountEvents(Handle[0]), 1);
    ok(CloseMixer(Handle[0]), "Close failed: %lu\n", GetLastError());
    ok(SetVolume(0x4000), "Setting the volume failed: %lu\n", GetLastError());
    ok(!IsSet(Event[0]) && !IsSet(Event[1]), "The event of a closed mixer is set\n");

    for (i = 0; i < 2; i++)
        CloseHandle(Event[i]);
}

/* The driver must neither read nor write where the program could not */
static void TestBadBuffers(ULONG LineId)
{
    static const LONG_PTR Bad[] = { 0, 0x1000, -0x10000, (LONG_PTR)1 << (sizeof(LONG_PTR) * 8 - 1) };
    SYSTEM_INFO System;
    PUCHAR Pages;
    DWORD Old, Value;
    ULONG i;

    for (i = 0; i < _countof(Bad); i++)
    {
        ok(!GetControls(LineId, 1, (PVOID)Bad[i]), "Got controls at %p\n", (PVOID)Bad[i]);
        ok(!AccessVolume(IOCTL_GETCONTROLDETAILS, 1, sizeof(DWORD), (PVOID)Bad[i]), "Got the volume at %p\n", (PVOID)Bad[i]);
        ok(!AccessVolume(IOCTL_SETCONTROLDETAILS, 1, sizeof(DWORD), (PVOID)Bad[i]), "Set the volume from %p\n", (PVOID)Bad[i]);
    }

    /* More than there is */
    ok(!AccessVolume(IOCTL_GETCONTROLDETAILS, 0x40000001, sizeof(DWORD), &Value), "Got 2^30 channels\n");
    ok(!AccessVolume(IOCTL_SETCONTROLDETAILS, 0xFFFFFFFF, 0xFFFFFFFF, &Value), "Set 2^32 channels\n");
    ok(!GetControls(LineId, 0, &Volume), "Got no controls\n");

    GetSystemInfo(&System);
    Pages = VirtualAlloc(NULL, 2 * System.dwPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ok(VirtualProtect(Pages + System.dwPageSize, System.dwPageSize, PAGE_NOACCESS, &Old), "Protecting failed\n");
    ok(!AccessVolume(IOCTL_GETCONTROLDETAILS, 2, sizeof(DWORD), Pages + System.dwPageSize - 4), "Got past the end\n");
    ok(AccessVolume(IOCTL_GETCONTROLDETAILS, 1, sizeof(DWORD), Pages + System.dwPageSize - 4),
       "Getting the volume failed: %lu\n", GetLastError());
    ok(VirtualProtect(Pages, System.dwPageSize, PAGE_READONLY, &Old), "Protecting failed\n");
    ok(!AccessVolume(IOCTL_GETCONTROLDETAILS, 1, sizeof(DWORD), Pages), "Wrote to a read-only page\n");
    ok(AccessVolume(IOCTL_SETCONTROLDETAILS, 1, sizeof(DWORD), Pages), "Setting the volume failed: %lu\n", GetLastError());
    VirtualFree(Pages, 0, MEM_RELEASE);
}

static void TestBadOpen(void)
{
    HANDLE Handle, Event = CreateEventW(NULL, FALSE, FALSE, NULL);

    ok(!OpenMixer(1000, Event, &Handle), "Opened mixer 1000\n");
    ok(!OpenMixer(1000, NULL, &Handle), "Opened mixer 1000 without an event\n");
    ok(!OpenMixer(Mixer, ULongToHandle(0xFFF0), &Handle), "Opened with a bad event\n");
    ok(!OpenMixer(Mixer, GetCurrentThread(), &Handle), "Opened with a thread as event\n");
    CloseHandle(Event);
}

/* Programs come and go while another one changes the volume */
static DWORD WINAPI LoadThread(PVOID Parameter)
{
    DWORD End = GetTickCount() + 3000, Failures = 0;
    HANDLE Handle, Event = CreateEventW(NULL, FALSE, FALSE, NULL);

    while ((LONG)(End - GetTickCount()) > 0)
    {
        if (Parameter)
        {
            Failures += !SetVolume(0x4000);
        }
        else if (OpenMixer(Mixer, Event, &Handle))
        {
            CountEvents(Handle);
            Failures += !CloseMixer(Handle);
        }
        else
        {
            Failures++;
        }
    }
    CloseHandle(Event);
    return Failures;
}

START_TEST(WdmaudMixer)
{
    HANDLE Threads[4];
    DWORD Original, Failures;
    ULONG LineId;
    int i;

    Device = OpenWdmaud();
    if (Device == INVALID_HANDLE_VALUE)
    {
        skip("No wdmaud device\n");
        return;
    }
    if (!FindVolume(&LineId))
    {
        skip("No mixer with an output volume\n");
        CloseHandle(Device);
        return;
    }

    ok(AccessVolume(IOCTL_GETCONTROLDETAILS, 1, sizeof(Original), &Original), "Getting the volume failed: %lu\n", GetLastError());
    TestChannels();
    TestEvents();
    TestBadBuffers(LineId);
    TestBadOpen();

    for (i = 0; i < 4; i++)
        Threads[i] = CreateThread(NULL, 0, LoadThread, (PVOID)(ULONG_PTR)(i & 1), 0, NULL);
    for (i = 0; i < 4; i++)
    {
        WaitForSingleObject(Threads[i], INFINITE);
        GetExitCodeThread(Threads[i], &Failures);
        ok(Failures == 0, "Thread %d: %lu requests failed\n", i, Failures);
        CloseHandle(Threads[i]);
    }

    ok(SetVolume(Original), "Setting the volume failed: %lu\n", GetLastError());
    ok(CloseHandle(Device), "Closing the device failed: %lu\n", GetLastError());
}
