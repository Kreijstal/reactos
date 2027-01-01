/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that writing back the cache of a disk leaves no kernel memory behind
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define FLUSHES 5000

/* Other programs use the pool too. A few hundred bytes for each flush are far more than this. */
#define MAX_PAGES 100

static
LONG
GetNonPagedPoolPages(void)
{
    SYSTEM_PERFORMANCE_INFORMATION Info;
    NTSTATUS Status;

    Status = NtQuerySystemInformation(SystemPerformanceInformation, &Info, sizeof(Info), NULL);
    ok(Status == STATUS_SUCCESS, "Status 0x%lx\n", Status);
    return NT_SUCCESS(Status) ? (LONG)Info.NonPagedPoolPages : 0;
}

START_TEST(FlushDisk)
{
    int Number, Found = 0;
    LONG Pages;
    WCHAR Name[32];
    HANDLE Disk;
    DWORD i;

    for (Number = 0; Number < 16; Number++)
    {
        StringCchPrintfW(Name, _countof(Name), L"\\\\.\\PhysicalDrive%d", Number);
        Disk = CreateFileW(Name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
        if (Disk == INVALID_HANDLE_VALUE)
            continue;

        /* A removable disk may have no medium, and real hardware can take long for each flush */
        if (!FlushFileBuffers(Disk))
        {
            skip("%ls: cannot flush, error %lu\n", Name, GetLastError());
            CloseHandle(Disk);
            continue;
        }
        Found++;

        Pages = GetNonPagedPoolPages();
        for (i = 0; i < FLUSHES; i++)
        {
            if (!FlushFileBuffers(Disk))
                break;
        }
        ok(i == FLUSHES, "%ls: flush %lu failed with error %lu\n", Name, i, GetLastError());
        Pages = GetNonPagedPoolPages() - Pages;
        ok(Pages < MAX_PAGES, "%ls: %d flushes use %ld more pages of the pool\n", Name, FLUSHES, Pages);
        CloseHandle(Disk);
    }

    if (!Found)
        skip("No disk found\n");
}
