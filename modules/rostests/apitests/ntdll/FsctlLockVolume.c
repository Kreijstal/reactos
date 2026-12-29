/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for FSCTL_LOCK_VOLUME on a volume with mapped files
 */

#include "precomp.h"
#include <winioctl.h>

/* Locks the volume and unlocks it again. Other programs may have a file of
 * the volume open for a moment, so a lock that has to work is tried again. */
static
DWORD
TryLock(
    _In_ HANDLE Volume,
    _In_ BOOL Expected)
{
    DWORD Returned, Error = ERROR_SUCCESS;
    ULONG i;

    for (i = 0; i < (Expected ? 20 : 1); i++)
    {
        if (DeviceIoControl(Volume, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &Returned, NULL))
        {
            ok(DeviceIoControl(Volume, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &Returned, NULL),
               "Unlocking failed with %lu\n", GetLastError());
            return ERROR_SUCCESS;
        }
        Error = GetLastError();
        if (Expected)
            Sleep(250);
    }
    return Error;
}

static
void
TestMapped(
    _In_ HANDLE Volume,
    _In_ PCWSTR FileName,
    _In_ BOOL Image)
{
    HANDLE File, Section;
    volatile UCHAR *View;
    DWORD Error;

    File = CreateFileW(FileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Image %d: opening failed with %lu\n", Image, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;
    Error = TryLock(Volume, FALSE);
    ok(Error == ERROR_ACCESS_DENIED, "Image %d, file open: got %lu\n", Image, Error);

    Section = CreateFileMappingW(File, NULL, PAGE_READONLY | (Image ? SEC_IMAGE : 0), 0, 0, NULL);
    ok(Section != NULL, "Image %d: creating the section failed with %lu\n", Image, GetLastError());
    CloseHandle(File);
    if (Section == NULL)
        return;

    /* No handle to a file of the volume is left from here on */
    Error = TryLock(Volume, FALSE);
    ok(Error == ERROR_ACCESS_DENIED, "Image %d, section open: got %lu\n", Image, Error);

    View = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL, "Image %d: mapping failed with %lu\n", Image, GetLastError());
    CloseHandle(Section);
    if (View == NULL)
        return;
    ok(View[0] == 'M', "Image %d: got %x\n", Image, View[0]);
    Error = TryLock(Volume, FALSE);
    ok(Error == ERROR_ACCESS_DENIED, "Image %d, mapped: got %lu\n", Image, Error);

    /* Pages which are still in memory do not count */
    UnmapViewOfFile((PVOID)View);
    Error = TryLock(Volume, TRUE);
    ok(Error == ERROR_SUCCESS, "Image %d, unmapped: got %lu\n", Image, Error);
}

START_TEST(FsctlLockVolume)
{
    WCHAR Module[MAX_PATH], TempPath[MAX_PATH], FileName[MAX_PATH], FileSystem[32];
    WCHAR VolumeName[] = L"\\\\.\\X:";
    WCHAR Root[] = L"X:\\";
    HANDLE Volume;

    if (!GetTempPathW(_countof(TempPath), TempPath) || TempPath[1] != L':')
    {
        skip("The temporary folder has no drive letter\n");
        return;
    }
    VolumeName[4] = Root[0] = TempPath[0];
    if (GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, _countof(FileSystem)))
        trace("%c: is %S\n", Root[0], FileSystem);

    Volume = CreateFileW(VolumeName, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (Volume == INVALID_HANDLE_VALUE)
    {
        skip("Opening the volume failed with %lu\n", GetLastError());
        return;
    }
    if (TryLock(Volume, TRUE) != ERROR_SUCCESS)
    {
        skip("%c: is in use\n", Root[0]);
        CloseHandle(Volume);
        return;
    }

    GetModuleFileNameW(NULL, Module, _countof(Module));
    ok(GetTempFileNameW(TempPath, L"lck", 0, FileName), "Error %lu\n", GetLastError());
    ok(CopyFileW(Module, FileName, FALSE), "Error %lu\n", GetLastError());
    /* On a CD the program is read-only, and so is the copy */
    SetFileAttributesW(FileName, FILE_ATTRIBUTE_NORMAL);

    TestMapped(Volume, FileName, FALSE);
    TestMapped(Volume, FileName, TRUE);

    ok(DeleteFileW(FileName), "Error %lu\n", GetLastError());
    CloseHandle(Volume);
}
