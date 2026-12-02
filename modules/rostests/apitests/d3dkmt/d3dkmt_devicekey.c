/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The registry key a WDDM display device reports in
 *              DISPLAY_DEVICE.DeviceKey
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * On Windows a WDDM display device's DeviceKey (and its HARDWARE\DEVICEMAP\VIDEO
 * value) is \Registry\Machine\System\CurrentControlSet\Control\Video\{VideoID}\0000.
 * {VideoID} is the device's VideoID value (Enum\...\Device Parameters), the
 * sibling key {VideoID}\Video names the miniport's service, and the 0000 key
 * carries a copy of the adapter's driver (software) key: the INF's
 * settings, e.g. an ICD's OpenGLDriverName/OpenGLVendorName, and the
 * HardwareInformation.* the miniport registers.  User mode (the Display
 * control panel, OpenGL ICDs) reads them there.
 */

#include "precomp.h"
#include <winuser.h>
#include <winreg.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>

static const WCHAR VideoPrefix[] =
    L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Video\\";
static const WCHAR MachinePrefix[] = L"\\Registry\\Machine\\";

/* Values dxgkrnl owns in the display settings key (display mode, GDI driver) */
static BOOL
IsDisplaySettingsValue(PCWSTR Name)
{
    return _wcsicmp(Name, L"InstalledDisplayDrivers") == 0 ||
           _wcsicmp(Name, L"Device Description") == 0 ||
           _wcsnicmp(Name, L"DefaultSettings.", 16) == 0 ||
           _wcsnicmp(Name, L"Attach.", 7) == 0;
}

static BOOL
IsWddmDisplay(PCWSTR DeviceName)
{
    PFN_D3DKMTOpenAdapterFromHdc pOpen =
        (PFN_D3DKMTOpenAdapterFromHdc)LoadD3DKMTProc("D3DKMTOpenAdapterFromHdc");
    PFN_D3DKMTCloseAdapter pClose =
        (PFN_D3DKMTCloseAdapter)LoadD3DKMTProc("D3DKMTCloseAdapter");
    D3DKMT_OPENADAPTERFROMHDC Open;
    D3DKMT_CLOSEADAPTER Close;
    HDC hdc;
    NTSTATUS Status;

    if (!pOpen || !pClose)
        return FALSE;
    hdc = CreateDCW(DeviceName, NULL, NULL, NULL);
    if (!hdc)
        return FALSE;
    ZeroMemory(&Open, sizeof(Open));
    Open.hDc = hdc;
    Status = pOpen(&Open);
    DeleteDC(hdc);
    if (!NT_SUCCESS(Status))
        return FALSE;
    Close.hAdapter = Open.hAdapter;
    pClose(&Close);
    return TRUE;
}

/* The display device (Display class) whose Device Parameters\VideoID is VideoId */
static HKEY
OpenDriverKeyOfVideoId(PCWSTR VideoId)
{
    SP_DEVINFO_DATA DevInfo;
    HDEVINFO DevSet;
    HKEY hDriverKey = NULL;
    DWORD i;

    DevSet = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, NULL, NULL, DIGCF_PRESENT);
    if (DevSet == INVALID_HANDLE_VALUE)
        return NULL;

    DevInfo.cbSize = sizeof(DevInfo);
    for (i = 0; hDriverKey == NULL && SetupDiEnumDeviceInfo(DevSet, i, &DevInfo); i++)
    {
        WCHAR Value[64];
        DWORD Size = sizeof(Value) - sizeof(WCHAR), Type;
        HKEY hDevKey;

        hDevKey = SetupDiOpenDevRegKey(DevSet, &DevInfo, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (hDevKey == INVALID_HANDLE_VALUE)
            continue;
        ZeroMemory(Value, sizeof(Value));
        if (RegQueryValueExW(hDevKey, L"VideoID", NULL, &Type, (BYTE *)Value, &Size) == ERROR_SUCCESS &&
            Type == REG_SZ && _wcsicmp(Value, VideoId) == 0)
        {
            hDriverKey = SetupDiOpenDevRegKey(DevSet, &DevInfo, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
            if (hDriverKey == INVALID_HANDLE_VALUE)
                hDriverKey = NULL;
            ok(hDriverKey != NULL, "the display device has no driver key: %lu\n", GetLastError());
        }
        RegCloseKey(hDevKey);
    }

    SetupDiDestroyDeviceInfoList(DevSet);
    return hDriverKey;
}

static void
CheckDriverValues(HKEY hDriverKey, HKEY hDeviceKey)
{
    BYTE Data[1024], Copy[1024];
    WCHAR Name[256];
    DWORD Index, NameLen, DataLen, CopyLen, Type, CopyType;
    ULONG Compared = 0;
    LONG Error;

    for (Index = 0; ; Index++)
    {
        NameLen = ARRAYSIZE(Name);
        DataLen = sizeof(Data);
        Error = RegEnumValueW(hDriverKey, Index, Name, &NameLen, NULL, &Type, Data, &DataLen);
        if (Error == ERROR_NO_MORE_ITEMS)
            break;
        if (Error != ERROR_SUCCESS || IsDisplaySettingsValue(Name))
            continue;

        CopyLen = sizeof(Copy);
        Error = RegQueryValueExW(hDeviceKey, Name, NULL, &CopyType, Copy, &CopyLen);
        ok(Error == ERROR_SUCCESS, "driver value '%S' is not in DeviceKey: %ld\n", Name, Error);
        if (Error != ERROR_SUCCESS)
            continue;
        ok(CopyType == Type && CopyLen == DataLen && memcmp(Copy, Data, DataLen) == 0,
           "DeviceKey's '%S' differs from the driver key's (type %lu/%lu, size %lu/%lu)\n",
           Name, CopyType, Type, CopyLen, DataLen);
        Compared++;
    }

    /* Every display miniport registers its hardware information */
    ok(Compared > 0, "the driver key has no values to find through DeviceKey\n");
    CopyLen = sizeof(Copy);
    Error = RegQueryValueExW(hDeviceKey, L"HardwareInformation.AdapterString", NULL, &CopyType,
                             Copy, &CopyLen);
    ok(Error == ERROR_SUCCESS, "DeviceKey lacks HardwareInformation.AdapterString: %ld\n", Error);
}

START_TEST(devicekey)
{
    DISPLAY_DEVICEW Dd;
    WCHAR VideoId[39], Path[160] = { 0 }, Service[64];
    PCWSTR Key, Tail;
    HKEY hDeviceKey, hVideoKey, hDriverKey;
    DWORD i, Size, Type;
    LONG Error;
    BOOL Found = FALSE;

    for (i = 0; !Found; i++)
    {
        ZeroMemory(&Dd, sizeof(Dd));
        Dd.cb = sizeof(Dd);
        if (!EnumDisplayDevicesW(NULL, i, &Dd, 0))
            break;
        Found = (Dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
    }
    if (!Found)
    {
        skip("no primary display device\n");
        return;
    }
    if (!IsWddmDisplay(Dd.DeviceName))
    {
        skip("%S is not a WDDM display\n", Dd.DeviceName);
        return;
    }

    /* \Registry\Machine\System\CurrentControlSet\Control\Video\{VideoID}\0000 */
    Key = Dd.DeviceKey;
    ok(_wcsnicmp(Key, VideoPrefix, ARRAYSIZE(VideoPrefix) - 1) == 0,
       "DeviceKey is '%S', not a Control\\Video key\n", Key);
    if (_wcsnicmp(Key, VideoPrefix, ARRAYSIZE(VideoPrefix) - 1) != 0)
        return;
    Tail = Key + ARRAYSIZE(VideoPrefix) - 1;
    ok(wcslen(Tail) == 38 + 5 && Tail[0] == L'{' && Tail[37] == L'}' &&
       _wcsicmp(Tail + 38, L"\\0000") == 0,
       "DeviceKey is '%S', not Control\\Video\\{VideoID}\\0000\n", Key);
    if (wcslen(Tail) < 38)
        return;
    lstrcpynW(VideoId, Tail, 39);

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Key + ARRAYSIZE(MachinePrefix) - 1, 0, KEY_READ,
                          &hDeviceKey);
    ok(Error == ERROR_SUCCESS, "cannot open DeviceKey: %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;

    /* {VideoID}\Video names the miniport's service */
    _snwprintf(Path, ARRAYSIZE(Path) - 1, L"System\\CurrentControlSet\\Control\\Video\\%s\\Video", VideoId);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Path, 0, KEY_READ, &hVideoKey);
    ok(Error == ERROR_SUCCESS, "cannot open %S: %ld\n", Path, Error);
    if (Error == ERROR_SUCCESS)
    {
        ZeroMemory(Service, sizeof(Service));
        Size = sizeof(Service) - sizeof(WCHAR);
        Error = RegQueryValueExW(hVideoKey, L"Service", NULL, &Type, (BYTE *)Service, &Size);
        ok(Error == ERROR_SUCCESS && Type == REG_SZ && Service[0] != UNICODE_NULL &&
           _wcsicmp(Service, L"dxgkrnl") != 0,
           "Video\\Service is '%S' (%ld), not the miniport's service\n", Service, Error);
        RegCloseKey(hVideoKey);
    }

    /* The adapter's driver key values are readable through DeviceKey */
    hDriverKey = OpenDriverKeyOfVideoId(VideoId);
    ok(hDriverKey != NULL, "no display device has VideoID %S\n", VideoId);
    if (hDriverKey)
    {
        CheckDriverValues(hDriverKey, hDeviceKey);
        RegCloseKey(hDriverKey);
    }

    RegCloseKey(hDeviceKey);
}
