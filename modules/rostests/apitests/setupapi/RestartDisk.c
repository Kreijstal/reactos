/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests taking a disk out and starting it again
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <windows.h>
#include <winioctl.h>
#include <ntddstor.h>
#include <setupapi.h>
#include <cfgmgr32.h>

static const GUID DiskInterface =
    {0x53f56307, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};

static BOOL GetDiskNumber(PCWSTR Name, DWORD *Number)
{
    STORAGE_DEVICE_NUMBER DeviceNumber;
    DWORD Returned;
    HANDLE Handle;
    BOOL Ret;

    Handle = CreateFileW(Name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Handle == INVALID_HANDLE_VALUE)
        return FALSE;
    Ret = DeviceIoControl(Handle, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                          &DeviceNumber, sizeof(DeviceNumber), &Returned, NULL);
    CloseHandle(Handle);
    /* CD-ROMs are counted separately */
    if (!Ret || DeviceNumber.DeviceType != FILE_DEVICE_DISK)
        return FALSE;
    *Number = DeviceNumber.DeviceNumber;
    return TRUE;
}

static BOOL FindDisk(DWORD Number, DEVINST *DevInst)
{
    union
    {
        SP_DEVICE_INTERFACE_DETAIL_DATA_W Detail;
        BYTE Buffer[1024];
    } u;
    SP_DEVICE_INTERFACE_DATA Interface;
    SP_DEVINFO_DATA Device;
    DWORD i, ThisNumber;
    BOOL Found = FALSE;
    HDEVINFO DevInfo;

    DevInfo = SetupDiGetClassDevsW(&DiskInterface, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (DevInfo == INVALID_HANDLE_VALUE)
        return FALSE;

    Interface.cbSize = sizeof(Interface);
    for (i = 0; !Found && SetupDiEnumDeviceInterfaces(DevInfo, NULL, &DiskInterface, i, &Interface); i++)
    {
        u.Detail.cbSize = sizeof(u.Detail);
        Device.cbSize = sizeof(Device);
        if (SetupDiGetDeviceInterfaceDetailW(DevInfo, &Interface, &u.Detail, sizeof(u), NULL, &Device) &&
            GetDiskNumber(u.Detail.DevicePath, &ThisNumber) && ThisNumber == Number)
        {
            *DevInst = Device.DevInst;
            Found = TRUE;
        }
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
    return Found;
}

static BOOL WaitForVolume(PCWSTR Root, BOOL Present)
{
    WCHAR Label[MAX_PATH];
    int i;

    for (i = 0; i < 100; i++)
    {
        if (!!GetVolumeInformationW(Root, Label, _countof(Label), NULL, NULL, NULL, NULL, 0) == Present)
            return TRUE;
        Sleep(100);
    }
    return FALSE;
}

static CONFIGRET Remove(DEVINST DevInst, PNP_VETO_TYPE *VetoType)
{
    WCHAR VetoName[MAX_DEVICE_ID_LEN] = L"";

    *VetoType = PNP_VetoTypeUnknown;
    return CM_Query_And_Remove_SubTreeW(DevInst, VetoType, VetoName, _countof(VetoName), CM_REMOVE_NO_RESTART);
}

static void TestDisk(WCHAR Letter, DEVINST Disk)
{
    WCHAR Root[] = L"?:\\", File[MAX_PATH], Device[MAX_PATH];
    ULONG Status, Problem;
    PNP_VETO_TYPE VetoType;
    CHAR Buffer[16];
    HANDLE Handle;
    CONFIGRET cr;
    DWORD Length;
    int i;

    Root[0] = Letter;
    if (!GetTempFileNameW(Root, L"rdk", 0, File))
    {
        skip("Cannot write to %S\n", Root);
        return;
    }

    /* An open file keeps the disk, and the volume stays usable */
    Handle = CreateFileW(File, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "CreateFileW failed with %lu\n", GetLastError());
    cr = Remove(Disk, &VetoType);
    ok(cr == CR_REMOVE_VETOED, "Removal with an open file returned 0x%lx\n", cr);
    ok(WriteFile(Handle, "before", 6, &Length, NULL) && Length == 6, "WriteFile failed with %lu\n", GetLastError());
    ok(FlushFileBuffers(Handle), "FlushFileBuffers failed with %lu\n", GetLastError());
    CloseHandle(Handle);
    ok(GetFileAttributesW(File) != INVALID_FILE_ATTRIBUTES, "The file is gone: %lu\n", GetLastError());

    /* So does a handle to the volume itself */
    wsprintfW(Device, L"\\\\.\\%c:", Letter);
    Handle = CreateFileW(Device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    ok(Handle != INVALID_HANDLE_VALUE, "CreateFileW failed with %lu\n", GetLastError());
    cr = Remove(Disk, &VetoType);
    ok(cr == CR_REMOVE_VETOED, "Removal with an open volume returned 0x%lx\n", cr);
    CloseHandle(Handle);

    /* Take it out and start it again, several times */
    for (i = 0; i < 3; i++)
    {
        ok(WaitForVolume(Root, TRUE), "%d: The volume is not there\n", i);
        cr = Remove(Disk, &VetoType);
        ok(cr == CR_SUCCESS, "%d: Removal returned 0x%lx, veto type %d\n", i, cr, VetoType);
        if (cr != CR_SUCCESS)
            break;
        ok(WaitForVolume(Root, FALSE), "%d: The volume is still there\n", i);

        cr = CM_Setup_DevNode(Disk, CM_SETUP_DEVNODE_READY);
        ok(cr == CR_SUCCESS, "%d: CM_Setup_DevNode returned 0x%lx\n", i, cr);
        ok(WaitForVolume(Root, TRUE), "%d: The volume did not come back\n", i);
        cr = CM_Get_DevNode_Status(&Status, &Problem, Disk, 0);
        ok(cr == CR_SUCCESS, "%d: CM_Get_DevNode_Status returned 0x%lx\n", i, cr);
        ok((Status & DN_STARTED) && !(Status & DN_HAS_PROBLEM),
           "%d: Status 0x%lx, problem %lu\n", i, Status, Problem);

        Handle = CreateFileW(File, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        ok(Handle != INVALID_HANDLE_VALUE, "%d: CreateFileW failed with %lu\n", i, GetLastError());
        if (Handle != INVALID_HANDLE_VALUE)
        {
            ok(ReadFile(Handle, Buffer, sizeof(Buffer), &Length, NULL) && Length == 6 && !memcmp(Buffer, "before", 6),
               "%d: The file has changed\n", i);
            CloseHandle(Handle);
        }
    }

    ok(DeleteFileW(File), "DeleteFileW failed with %lu\n", GetLastError());
}

START_TEST(RestartDisk)
{
    WCHAR Root[] = L"?:\\", Volume[] = L"\\\\.\\?:", Windows[MAX_PATH];
    DWORD Number, SystemNumber = ~0u, Tested[26], TestedCount = 0, i;
    UINT DriveType;
    DEVINST Disk;
    WCHAR Letter;

    if (sizeof(PVOID) == 4)
    {
        BOOL Wow64 = FALSE;
        if (IsWow64Process(GetCurrentProcess(), &Wow64) && Wow64)
        {
            skip("A 32-bit program cannot control devices of a 64-bit system\n");
            return;
        }
    }

    GetWindowsDirectoryW(Windows, _countof(Windows));
    Volume[4] = Windows[0];
    GetDiskNumber(Volume, &SystemNumber);

    for (Letter = L'C'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Volume[4] = Letter;
        if (Letter == Windows[0])
            continue;
        DriveType = GetDriveTypeW(Root);
        if ((DriveType != DRIVE_FIXED && DriveType != DRIVE_REMOVABLE) ||
            !GetDiskNumber(Volume, &Number) || Number == SystemNumber)
        {
            continue;
        }
        for (i = 0; i < TestedCount && Tested[i] != Number; i++);
        if (i < TestedCount || !FindDisk(Number, &Disk))
            continue;

        Tested[TestedCount++] = Number;
        trace("Testing %S on disk %lu\n", Root, Number);
        TestDisk(Letter, Disk);
    }

    if (!TestedCount)
        skip("This needs a disk without the system on it\n");
}
