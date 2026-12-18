/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for NetScheduleJobEnum
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <lmcons.h>
#include <lmat.h>
#include <lmapibuf.h>
#include <lmerr.h>

#define TEST_JOBS 3

/* Enumerating one job at a time returns every job once */
START_TEST(NetScheduleJobEnum)
{
    static const WCHAR *Commands[TEST_JOBS] =
        { L"rostest_job_command_one", L"rostest_job_command_two", L"rostest_job_command_three" };
    DWORD JobIds[TEST_JOBS] = { MAXDWORD, MAXDWORD, MAXDWORD };
    BOOL Seen[TEST_JOBS] = { FALSE };
    AT_INFO Info;
    PAT_ENUM Buffer;
    DWORD Read, Total, Resume = 0, Calls = 0, i, j;
    NET_API_STATUS Status;

    for (i = 0; i < TEST_JOBS; i++)
    {
        ZeroMemory(&Info, sizeof(Info));
        Info.JobTime = 23 * 3600 * 1000;  /* 23:00, only today if not yet past */
        Info.Command = (LPWSTR)Commands[i];
        Status = NetScheduleJobAdd(NULL, (LPBYTE)&Info, &JobIds[i]);
        ok(Status == NERR_Success, "NetScheduleJobAdd(%lu) returned %lu\n", i, Status);
        if (Status != NERR_Success)
        {
            skip("The schedule service is not available\n");
            goto Cleanup;
        }
    }

    do
    {
        Buffer = NULL;
        Read = Total = 0;
        /* Room for one entry only */
        Status = NetScheduleJobEnum(NULL, (LPBYTE *)&Buffer, sizeof(AT_ENUM) + 64, &Read, &Total, &Resume);
        ok(Status == NERR_Success || Status == ERROR_MORE_DATA,
           "NetScheduleJobEnum returned %lu\n", Status);
        if (Status != NERR_Success && Status != ERROR_MORE_DATA)
            break;
        for (i = 0; i < Read; i++)
        {
            for (j = 0; j < TEST_JOBS; j++)
            {
                if (Buffer[i].JobId != JobIds[j])
                    continue;
                ok(!Seen[j], "Job %lu returned twice\n", JobIds[j]);
                Seen[j] = TRUE;
            }
        }
        if (Buffer)
            NetApiBufferFree(Buffer);
    } while (Status == ERROR_MORE_DATA && ++Calls < 64);

    for (j = 0; j < TEST_JOBS; j++)
        ok(Seen[j], "Job %lu (%S) was not enumerated\n", JobIds[j], Commands[j]);

Cleanup:
    for (i = 0; i < TEST_JOBS; i++)
    {
        if (JobIds[i] != MAXDWORD)
            NetScheduleJobDel(NULL, JobIds[i], JobIds[i]);
    }
}
