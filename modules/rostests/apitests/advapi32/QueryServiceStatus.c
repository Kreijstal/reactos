/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for the reported state of loaded kernel drivers
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <ndk/obfuncs.h>

/*
 * Every driver that has a driver object in \Driver is loaded, whether it was
 * started at boot, by the SCM or by PnP when its device arrived. The SCM
 * must report such a driver service as running.
 */
START_TEST(QueryServiceStatus)
{
    UNICODE_STRING DirName = RTL_CONSTANT_STRING(L"\\Driver");
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE DirHandle;
    NTSTATUS Status;
    ULONG Context = 0, ReturnLength;
    union
    {
        OBJECT_DIRECTORY_INFORMATION Info;
        UCHAR Buffer[sizeof(OBJECT_DIRECTORY_INFORMATION) + 2 * MAX_PATH * sizeof(WCHAR)];
    } Dir;
    SC_HANDLE hScm, hService;
    SERVICE_STATUS ServiceStatus;
    SERVICE_STATUS_PROCESS StatusProcess;
    DWORD BytesNeeded;
    WCHAR Name[MAX_PATH];
    ULONG Checked = 0;

    InitializeObjectAttributes(&ObjectAttributes, &DirName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenDirectoryObject(&DirHandle, DIRECTORY_QUERY, &ObjectAttributes);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    ok(hScm != NULL, "OpenSCManagerW failed: %lu\n", GetLastError());
    if (!hScm)
    {
        NtClose(DirHandle);
        return;
    }

    for (;;)
    {
        Status = NtQueryDirectoryObject(DirHandle, &Dir, sizeof(Dir), TRUE, FALSE,
                                        &Context, &ReturnLength);
        if (!NT_SUCCESS(Status))
            break;

        StringCchCopyNW(Name, _countof(Name), Dir.Info.Name.Buffer,
                        Dir.Info.Name.Length / sizeof(WCHAR));

        hService = OpenServiceW(hScm, Name, SERVICE_QUERY_STATUS);
        if (!hService)
            continue; /* a driver object without a service (e.g. a raw driver) */

        ok(QueryServiceStatus(hService, &ServiceStatus),
           "QueryServiceStatus(%S) failed: %lu\n", Name, GetLastError());
        if (ServiceStatus.dwServiceType & SERVICE_DRIVER)
        {
            ok(ServiceStatus.dwCurrentState == SERVICE_RUNNING,
               "Driver %S is loaded but QueryServiceStatus reports state %lu\n",
               Name, ServiceStatus.dwCurrentState);

            ok(QueryServiceStatusEx(hService, SC_STATUS_PROCESS_INFO, (LPBYTE)&StatusProcess,
                                    sizeof(StatusProcess), &BytesNeeded),
               "QueryServiceStatusEx(%S) failed: %lu\n", Name, GetLastError());
            ok(StatusProcess.dwCurrentState == SERVICE_RUNNING,
               "Driver %S is loaded but QueryServiceStatusEx reports state %lu\n",
               Name, StatusProcess.dwCurrentState);
            Checked++;
        }

        CloseServiceHandle(hService);
    }

    ok_ntstatus(Status, STATUS_NO_MORE_ENTRIES);
    ok(Checked > 0, "No loaded driver service found\n");
    trace("Checked %lu loaded driver services\n", Checked);

    CloseServiceHandle(hScm);
    NtClose(DirHandle);
}
