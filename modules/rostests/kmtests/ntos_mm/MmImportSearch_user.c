/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Where drivers find what they import, user-mode test
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * A driver that imports from an export driver which is not loaded yet loads
 * it, from its own folder or from system32\drivers, wherever the driver
 * itself is installed. The export driver goes away with its last user, and
 * a driver whose import fails to initialize does not load.
 */

#include <kmt_test.h>
#include <psapi.h>

#include "../kmtest/kmtest.h"

#define DRIVER_NAME     L"mmimportsearch_drv.sys"
#define LIBRARY_NAME    L"mmimportlib.sys"
#define SERVICE_NAME    L"Kmtest-MmImportSearch"
#define LIBRARY_KEY     L"SYSTEM\\CurrentControlSet\\Services\\mmimportlib"

static
BOOLEAN
IsLibraryLoaded(VOID)
{
    static PVOID Drivers[1024];
    WCHAR Name[MAX_PATH];
    DWORD Needed, i;

    if (!EnumDeviceDrivers(Drivers, sizeof(Drivers), &Needed))
    {
        ok(FALSE, "EnumDeviceDrivers failed with %lu\n", GetLastError());
        return FALSE;
    }

    for (i = 0; i < min(Needed, sizeof(Drivers)) / sizeof(Drivers[0]); i++)
    {
        if (GetDeviceDriverBaseNameW(Drivers[i], Name, RTL_NUMBER_OF(Name)) &&
            !_wcsicmp(Name, LIBRARY_NAME))
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* Loads the driver at the path and unloads it again */
static
DWORD
LoadDriver(
    _In_ SC_HANDLE Manager,
    _In_ PCWSTR Path,
    _Out_ PBOOLEAN LibraryLoaded)
{
    SERVICE_STATUS Status;
    SC_HANDLE Service;
    DWORD Error = ERROR_SUCCESS;

    *LibraryLoaded = FALSE;
    Service = CreateServiceW(Manager, SERVICE_NAME, NULL, SERVICE_ALL_ACCESS,
                             SERVICE_KERNEL_DRIVER, SERVICE_DEMAND_START,
                             SERVICE_ERROR_IGNORE, Path, NULL, NULL, NULL, NULL, NULL);
    if (!Service)
        return GetLastError();

    if (StartServiceW(Service, 0, NULL))
    {
        *LibraryLoaded = IsLibraryLoaded();
        ok(ControlService(Service, SERVICE_CONTROL_STOP, &Status),
           "Stopping the driver failed with %lu\n", GetLastError());
    }
    else
    {
        Error = GetLastError();
    }

    ok(DeleteService(Service), "DeleteService failed with %lu\n", GetLastError());
    CloseServiceHandle(Service);
    return Error;
}

START_TEST(MmImportSearch)
{
    WCHAR Folder[MAX_PATH], Driver[MAX_PATH + 32], Library[MAX_PATH + 32];
    WCHAR TempDriver[MAX_PATH + 32], SystemLibrary[MAX_PATH + 32];
    BOOLEAN Loaded, Copied;
    SC_HANDLE Manager;
    DWORD Error, One = 1;
    HKEY Key;

    if (IsLibraryLoaded())
    {
        skip(FALSE, "The export driver is loaded already\n");
        return;
    }

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    ok(Manager != NULL, "OpenSCManager failed with %lu\n", GetLastError());
    if (!Manager)
        return;

    GetModuleFileNameW(NULL, Folder, RTL_NUMBER_OF(Folder));
    wcsrchr(Folder, L'\\')[1] = UNICODE_NULL;
    StringCbPrintfW(Driver, sizeof(Driver), L"%ls%ls", Folder, DRIVER_NAME);
    StringCbPrintfW(Library, sizeof(Library), L"%ls%ls", Folder, LIBRARY_NAME);
    GetTempPathW(RTL_NUMBER_OF(Folder), Folder);
    StringCbPrintfW(TempDriver, sizeof(TempDriver), L"%ls%ls", Folder, DRIVER_NAME);
    GetSystemDirectoryW(Folder, RTL_NUMBER_OF(Folder));
    StringCbPrintfW(SystemLibrary, sizeof(SystemLibrary), L"%ls\\drivers\\%ls", Folder, LIBRARY_NAME);

    /* Next to the driver. The second round has to load the library again */
    Error = LoadDriver(Manager, Driver, &Loaded);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    ok(Loaded, "The export driver is not loaded\n");
    ok(!IsLibraryLoaded(), "The export driver is still loaded\n");
    Error = LoadDriver(Manager, Driver, &Loaded);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    ok(Loaded, "The export driver is not loaded\n");
    ok(!IsLibraryLoaded(), "The export driver is still loaded\n");

    /* In system32\drivers only, the driver is somewhere else */
    ok(CopyFileW(Driver, TempDriver, FALSE), "CopyFile failed with %lu\n", GetLastError());
    Copied = (BOOLEAN)CopyFileW(Library, SystemLibrary, TRUE);
    if (Copied || GetFileAttributesW(SystemLibrary) != INVALID_FILE_ATTRIBUTES)
    {
        Error = LoadDriver(Manager, TempDriver, &Loaded);
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
        ok(Loaded, "The export driver is not loaded\n");
        ok(!IsLibraryLoaded(), "The export driver is still loaded\n");
        if (Copied)
        {
            SetFileAttributesW(SystemLibrary, FILE_ATTRIBUTE_NORMAL);
            ok(DeleteFileW(SystemLibrary), "DeleteFile failed with %lu\n", GetLastError());
        }
    }
    else
    {
        skip(FALSE, "Cannot write to system32\\drivers\n");
    }

    /* Nowhere */
    if (GetFileAttributesW(SystemLibrary) == INVALID_FILE_ATTRIBUTES)
    {
        Error = LoadDriver(Manager, TempDriver, &Loaded);
        ok(Error != ERROR_SUCCESS, "The driver loaded without its import\n");
        ok(!IsLibraryLoaded(), "The export driver is loaded\n");
    }
    SetFileAttributesW(TempDriver, FILE_ATTRIBUTE_NORMAL);
    ok(DeleteFileW(TempDriver), "DeleteFile failed with %lu\n", GetLastError());

    /* The export driver refuses to work */
    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, LIBRARY_KEY, 0, NULL, 0,
                            KEY_ALL_ACCESS, NULL, &Key, NULL);
    ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
    if (Error == ERROR_SUCCESS)
    {
        RegSetValueExW(Key, L"Fail", 0, REG_DWORD, (const BYTE *)&One, sizeof(One));
        RegCloseKey(Key);

        Error = LoadDriver(Manager, Driver, &Loaded);
        ok(Error != ERROR_SUCCESS, "The driver loaded without its import\n");
        ok(!IsLibraryLoaded(), "The export driver is still loaded\n");

        RegDeleteKeyW(HKEY_LOCAL_MACHINE, LIBRARY_KEY);
        Error = LoadDriver(Manager, Driver, &Loaded);
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
        ok(Loaded, "The export driver is not loaded\n");
    }

    CloseServiceHandle(Manager);
}
