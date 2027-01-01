/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for IOCTL_MOUNTMGR_DELETE_POINTS and IOCTL_MOUNTMGR_VOLUME_MOUNT_POINT_CREATED/DELETED
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winreg.h>

#define OTHER_ENTRY L"#{11111111-2222-3333-4444-555555555551}"
#define OWN_ENTRY   L"#{11111111-2222-3333-4444-555555555552}"

static ULONG PointsBuffer[4096];

/* Asks for the points of a drive, by its letter or by its device name */
static
PMOUNTMGR_MOUNT_POINTS
SendPoint(
    _In_ HANDLE Manager,
    _In_ DWORD Code,
    _In_ BOOL ByLetter,
    _In_reads_bytes_(Length) const WCHAR *Name,
    _In_ USHORT Length,
    _Out_ PVOID Buffer,
    _In_ DWORD BufferLength)
{
    struct
    {
        MOUNTMGR_MOUNT_POINT Point;
        WCHAR Name[128];
    } Input;
    DWORD Returned;

    ZeroMemory(&Input, sizeof(Input));
    if (Length > sizeof(Input.Name))
        return NULL;
    CopyMemory(Input.Name, Name, Length);
    if (ByLetter)
    {
        Input.Point.SymbolicLinkNameOffset = sizeof(Input.Point);
        Input.Point.SymbolicLinkNameLength = Length;
    }
    else
    {
        Input.Point.DeviceNameOffset = sizeof(Input.Point);
        Input.Point.DeviceNameLength = Length;
    }

    if (!DeviceIoControl(Manager, Code, &Input, sizeof(Input.Point) + Length,
                         Buffer, BufferLength, &Returned, NULL))
    {
        return NULL;
    }
    return Buffer;
}

static
BOOL
CreatePoint(
    _In_ HANDLE Manager,
    _In_ const MOUNTMGR_MOUNT_POINTS *Points,
    _In_ const MOUNTMGR_MOUNT_POINT *Point)
{
    struct
    {
        MOUNTMGR_CREATE_POINT_INPUT Header;
        WCHAR Names[256];
    } Input;
    DWORD Returned;

    if ((ULONG)Point->SymbolicLinkNameLength + Point->DeviceNameLength > sizeof(Input.Names))
        return FALSE;

    Input.Header.SymbolicLinkNameOffset = sizeof(Input.Header);
    Input.Header.SymbolicLinkNameLength = Point->SymbolicLinkNameLength;
    Input.Header.DeviceNameOffset = sizeof(Input.Header) + Point->SymbolicLinkNameLength;
    Input.Header.DeviceNameLength = Point->DeviceNameLength;
    CopyMemory(Input.Names, (PBYTE)Points + Point->SymbolicLinkNameOffset, Point->SymbolicLinkNameLength);
    CopyMemory((PBYTE)Input.Names + Point->SymbolicLinkNameLength,
               (PBYTE)Points + Point->DeviceNameOffset, Point->DeviceNameLength);

    return DeviceIoControl(Manager, IOCTL_MOUNTMGR_CREATE_POINT, &Input,
                           sizeof(Input.Header) + Point->SymbolicLinkNameLength + Point->DeviceNameLength,
                           NULL, 0, &Returned, NULL);
}

/*
 * Deleting all the points of a volume removes the entry that says that it
 * wants no drive letter, and leaves the ones of other volumes alone.
 */
static
void
TestNoDriveLetterEntry(
    _In_ HANDLE Manager,
    _In_ WCHAR Letter)
{
    static ULONG Deleted[4096];
    WCHAR Name[] = L"\\DosDevices\\?:", Root[] = L"?:\\", Volume[64];
    PMOUNTMGR_MOUNT_POINTS Points;
    PMOUNTMGR_MOUNT_POINT Point;
    WCHAR DeviceName[64];
    USHORT DeviceNameLength;
    BYTE Id[512];
    DWORD Error, IdLength, i;
    HKEY Key;

    Name[12] = Root[0] = Letter;
    Points = SendPoint(Manager, IOCTL_MOUNTMGR_QUERY_POINTS, TRUE, Name, 14 * sizeof(WCHAR),
                       PointsBuffer, sizeof(PointsBuffer));
    ok(Points != NULL && Points->NumberOfMountPoints == 1, "No point for %C:, error %lu\n", Letter, GetLastError());
    if (!Points || Points->NumberOfMountPoints != 1)
        return;

    Point = &Points->MountPoints[0];
    IdLength = Point->UniqueIdLength;
    DeviceNameLength = Point->DeviceNameLength;
    if (IdLength < 4 || IdLength > sizeof(Id) || DeviceNameLength > sizeof(DeviceName))
    {
        skip("The ID has %lu bytes\n", IdLength);
        return;
    }
    CopyMemory(Id, (PBYTE)Points + Point->UniqueIdOffset, IdLength);
    CopyMemory(DeviceName, (PBYTE)Points + Point->DeviceNameOffset, DeviceNameLength);

    /* These are needed to put everything back */
    Points = SendPoint(Manager, IOCTL_MOUNTMGR_QUERY_POINTS, FALSE, DeviceName, DeviceNameLength,
                       PointsBuffer, sizeof(PointsBuffer));
    ok(Points != NULL && Points->NumberOfMountPoints != 0, "No points for the device, error %lu\n", GetLastError());
    if (!Points || Points->NumberOfMountPoints == 0)
        return;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\MountedDevices", 0, KEY_READ | KEY_WRITE, &Key);
    if (Error != ERROR_SUCCESS)
    {
        skip("No access to the registry, error %lu\n", Error);
        return;
    }
    RegSetValueExW(Key, OWN_ENTRY, 0, REG_BINARY, Id, IdLength);
    Id[IdLength - 1] ^= 0xFF;
    RegSetValueExW(Key, OTHER_ENTRY, 0, REG_BINARY, Id, IdLength);

    ok(SendPoint(Manager, IOCTL_MOUNTMGR_DELETE_POINTS, FALSE, DeviceName, DeviceNameLength,
                 Deleted, sizeof(Deleted)) != NULL, "Deletion failed with %lu\n", GetLastError());
    ok(GetDriveTypeW(Root) == DRIVE_NO_ROOT_DIR, "%C: is still there\n", Letter);

    Error = RegQueryValueExW(Key, OWN_ENTRY, NULL, NULL, NULL, NULL);
    ok(Error == ERROR_FILE_NOT_FOUND, "Entry of the volume: %lu\n", Error);
    Error = RegQueryValueExW(Key, OTHER_ENTRY, NULL, NULL, NULL, NULL);
    ok(Error == ERROR_SUCCESS, "Entry of another volume: %lu\n", Error);

    for (i = 0; i < Points->NumberOfMountPoints; i++)
        ok(CreatePoint(Manager, Points, &Points->MountPoints[i]), "Point %lu is lost, error %lu\n", i, GetLastError());
    ok(GetDriveTypeW(Root) == DRIVE_FIXED, "%C: did not come back\n", Letter);
    ok(GetVolumeNameForVolumeMountPointW(Root, Volume, _countof(Volume)),
       "%C: has no volume name, error %lu\n", Letter, GetLastError());

    RegDeleteValueW(Key, OWN_ENTRY);
    RegDeleteValueW(Key, OTHER_ENTRY);
    RegCloseKey(Key);
}

static
BOOL
SendVolumePoint(
    _In_ HANDLE Manager,
    _In_ DWORD Code,
    _In_ const WCHAR *Source,
    _In_ const WCHAR *Target,
    _In_ USHORT SourceOffset,
    _In_ USHORT TargetOffset)
{
    struct
    {
        MOUNTMGR_VOLUME_MOUNT_POINT Header;
        WCHAR Names[256];
    } Input;
    USHORT SourceLength = (USHORT)(lstrlenW(Source) * sizeof(WCHAR));
    USHORT TargetLength = (USHORT)(lstrlenW(Target) * sizeof(WCHAR));
    DWORD Returned;

    Input.Header.SourceVolumeNameOffset = sizeof(Input.Header) + SourceOffset;
    Input.Header.SourceVolumeNameLength = SourceLength;
    Input.Header.TargetVolumeNameOffset = sizeof(Input.Header) + SourceLength + TargetOffset;
    Input.Header.TargetVolumeNameLength = TargetLength;
    CopyMemory(Input.Names, Source, SourceLength);
    CopyMemory((PBYTE)Input.Names + SourceLength, Target, TargetLength);

    SetLastError(0xdeadbeef);
    return DeviceIoControl(Manager, Code, &Input, sizeof(Input.Header) + SourceLength + TargetLength,
                           NULL, 0, &Returned, NULL);
}

static
void
TestVolumeMountPoint(
    _In_ HANDLE Manager,
    _In_ WCHAR Letter,
    _In_ WCHAR TargetLetter)
{
    static const DWORD Codes[] =
    {
        IOCTL_MOUNTMGR_VOLUME_MOUNT_POINT_CREATED, IOCTL_MOUNTMGR_VOLUME_MOUNT_POINT_DELETED
    };
    WCHAR Folder[] = L"?:\\mountmgr_test", Source[] = L"\\??\\?:\\mountmgr_test";
    WCHAR Root[] = L"?:\\", Target[64];
    DWORD i;
    BOOL Ret;

    Folder[0] = Source[4] = Letter;
    Root[0] = TargetLetter;
    if (!GetVolumeNameForVolumeMountPointW(Root, Target, _countof(Target)))
    {
        skip("No volume name for %C:, error %lu\n", TargetLetter, GetLastError());
        return;
    }
    /* \\?\Volume{...}\ -> \??\Volume{...} */
    Target[1] = L'?';
    Target[lstrlenW(Target) - 1] = UNICODE_NULL;

    Ret = CreateDirectoryW(Folder, NULL);
    ok(Ret, "No folder %S, error %lu\n", Folder, GetLastError());

    for (i = 0; i < _countof(Codes); i++)
    {
        /* Names that reach over the end of the buffer */
        ok(!SendVolumePoint(Manager, Codes[i], Source, Target, 0xFF00, 0), "Request %lu: success\n", i);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "Request %lu: error %lu\n", i, GetLastError());
        ok(!SendVolumePoint(Manager, Codes[i], Source, Target, 0, 2), "Request %lu: success\n", i);
        ok(GetLastError() == ERROR_INVALID_PARAMETER, "Request %lu: error %lu\n", i, GetLastError());
    }

    /*
     * The folder is not really a mount point, so the manager is free to forget
     * about it at any time: the result of the deletion depends on that.
     */
    for (i = 0; i < 3; i++)
    {
        Ret = SendVolumePoint(Manager, Codes[0], Source, Target, 0, 0);
        ok(Ret, "Creation %lu failed with %lu\n", i, GetLastError());
    }
    for (i = 0; i < 3; i++)
    {
        Ret = SendVolumePoint(Manager, Codes[1], Source, Target, 0, 0);
        trace("Deletion %lu: %d, error %lu\n", i, Ret, GetLastError());
    }

    /* No handle to the folder is left */
    Ret = RemoveDirectoryW(Folder);
    ok(Ret, "The folder is still in use, error %lu\n", GetLastError());
    ok(GetFileAttributesW(Folder) == INVALID_FILE_ATTRIBUTES, "The folder is still there\n");
}

START_TEST(VolumePoints)
{
    WCHAR Windows[MAX_PATH], Temp[MAX_PATH], Root[] = L"?:\\", Letter, Found = 0, Second = 0;
    HANDLE Manager;
    DWORD Drives = GetLogicalDrives(), Flags;

    GetWindowsDirectoryW(Windows, _countof(Windows));
    GetTempPathW(_countof(Temp), Temp);

    /* Take writable fixed disks that nobody needs right now */
    for (Letter = L'A'; Letter <= L'Z'; Letter++)
    {
        Root[0] = Letter;
        if (!(Drives & (1 << (Letter - L'A'))) || GetDriveTypeW(Root) != DRIVE_FIXED ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, &Flags, NULL, 0) ||
            (Flags & FILE_READ_ONLY_VOLUME))
        {
            continue;
        }
        if (!Found && Letter != towupper(Windows[0]) && Letter != towupper(Temp[0]))
            Found = Letter;
        else if (!Second)
            Second = Letter;
    }
    if (!Found)
    {
        skip("No volume to play with\n");
        return;
    }

    Manager = GetMountMgrHandle(FILE_GENERIC_READ | FILE_GENERIC_WRITE);
    if (!Manager)
    {
        skip("MountMgr unavailable\n");
        return;
    }

    trace("Using %C:\n", Found);
    TestNoDriveLetterEntry(Manager, Found);
    if (Second)
        TestVolumeMountPoint(Manager, Found, Second);
    else
        skip("Only one volume\n");

    CloseHandle(Manager);
}
