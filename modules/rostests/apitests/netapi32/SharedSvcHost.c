/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Stopping one service of a shared svchost leaves the RPC
 *              interfaces of the other services in it served
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <stdio.h>
#include <windef.h>
#include <winbase.h>
#include <winsvc.h>
#include <lmcons.h>
#include <lmapibuf.h>
#include <lmat.h>
#include <lmerr.h>
#include <lmserver.h>
#include <lmwksta.h>

/* A stopped RPC server may leave the client waiting on the pipe: probe on
 * a worker thread so a dead interface fails the test instead of hanging it */
typedef enum _PROBE
{
    ProbeWorkstation,
    ProbeServer,
    ProbeSchedule
} PROBE;

static DWORD WINAPI
ProbeThread(LPVOID Param)
{
    PROBE Probe = (PROBE)(ULONG_PTR)Param;
    NET_API_STATUS Status;
    LPBYTE Buffer = NULL;
    DWORD Read = 0, Total = 0, Resume = 0;

    switch (Probe)
    {
        case ProbeWorkstation:
            Status = NetWkstaGetInfo(NULL, 100, &Buffer);
            break;
        case ProbeServer:
            Status = NetServerGetInfo(NULL, 101, &Buffer);
            break;
        case ProbeSchedule:
            Status = NetScheduleJobEnum(NULL, &Buffer, MAX_PREFERRED_LENGTH,
                                        &Read, &Total, &Resume);
            break;
        default:
            Status = ERROR_INVALID_PARAMETER;
            break;
    }

    if (Buffer)
        NetApiBufferFree(Buffer);
    return Status;
}

static DWORD
CallProbe(PROBE Probe)
{
    HANDLE hThread;
    DWORD Status = WAIT_TIMEOUT;

    hThread = CreateThread(NULL, 0, ProbeThread, (LPVOID)(ULONG_PTR)Probe, 0, NULL);
    ok(hThread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!hThread)
        return ERROR_GEN_FAILURE;

    if (WaitForSingleObject(hThread, 30000) == WAIT_OBJECT_0)
        GetExitCodeThread(hThread, &Status);
    else
        TerminateThread(hThread, WAIT_TIMEOUT);

    CloseHandle(hThread);
    return Status;
}

static BOOL
WaitForState(SC_HANDLE hService, DWORD State, SERVICE_STATUS_PROCESS *Process)
{
    DWORD Needed, i;

    for (i = 0; i < 300; i++)
    {
        if (!QueryServiceStatusEx(hService, SC_STATUS_PROCESS_INFO, (LPBYTE)Process,
                                  sizeof(*Process), &Needed))
            return FALSE;
        if (Process->dwCurrentState == State)
            return TRUE;
        Sleep(100);
    }
    return FALSE;
}

static void
CheckProbes(PCSTR Stopped, BOOL Workstation, BOOL Server, BOOL Schedule)
{
    if (Workstation)
        ok_long(CallProbe(ProbeWorkstation), NERR_Success);
    if (Server)
        ok_long(CallProbe(ProbeServer), NERR_Success);
    if (Schedule)
        ok_long(CallProbe(ProbeSchedule), NERR_Success);
    trace("checked the services left running after stopping %s\n", Stopped);
}

/* Stop one service of the svchost that serves the workstation service and
 * check that the other services in it still answer, then start it again */
static void
TestStopOne(SC_HANDLE hScm, PCWSTR Name, PCSTR NameA,
            BOOL Workstation, BOOL Server, BOOL Schedule)
{
    SC_HANDLE hService, hWks;
    SERVICE_STATUS_PROCESS Process, WksProcess;
    SERVICE_STATUS Status;
    DWORD Needed;

    hWks = OpenServiceW(hScm, L"LanmanWorkstation", SERVICE_QUERY_STATUS);
    hService = OpenServiceW(hScm, Name, SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START);
    if (!hService || !hWks)
    {
        skip("Cannot open %s (%lu)\n", NameA, GetLastError());
        goto Cleanup;
    }

    if (!QueryServiceStatusEx(hService, SC_STATUS_PROCESS_INFO, (LPBYTE)&Process,
                              sizeof(Process), &Needed) ||
        !QueryServiceStatusEx(hWks, SC_STATUS_PROCESS_INFO, (LPBYTE)&WksProcess,
                              sizeof(WksProcess), &Needed) ||
        Process.dwCurrentState != SERVICE_RUNNING ||
        WksProcess.dwCurrentState != SERVICE_RUNNING)
    {
        skip("%s or LanmanWorkstation is not running\n", NameA);
        goto Cleanup;
    }

    if (Process.dwProcessId != WksProcess.dwProcessId)
    {
        skip("%s does not share the workstation service process\n", NameA);
        goto Cleanup;
    }

    /* Everything answers before the stop */
    CheckProbes("nothing", Workstation, Server, Schedule);

    ok(ControlService(hService, SERVICE_CONTROL_STOP, &Status),
       "Stopping %s failed: %lu\n", NameA, GetLastError());
    ok(WaitForState(hService, SERVICE_STOPPED, &Process), "%s did not stop\n", NameA);

    CheckProbes(NameA, Workstation, Server, Schedule);

    ok(StartServiceW(hService, 0, NULL), "Starting %s failed: %lu\n", NameA, GetLastError());
    ok(WaitForState(hService, SERVICE_RUNNING, &Process), "%s did not start\n", NameA);

    /* The restarted service serves its interface again */
    CheckProbes(NameA, TRUE, TRUE, TRUE);

Cleanup:
    if (hService)
        CloseServiceHandle(hService);
    if (hWks)
        CloseServiceHandle(hWks);
}

START_TEST(SharedSvcHost)
{
    SC_HANDLE hScm;

    hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!hScm)
    {
        skip("OpenSCManagerW failed: %lu\n", GetLastError());
        return;
    }

    /* The Task Scheduler and the Computer Browser share svchost -k netsvcs
     * with the workstation and server services, and nothing depends on them */
    TestStopOne(hScm, L"Schedule", "Schedule", TRUE, TRUE, FALSE);
    TestStopOne(hScm, L"Browser", "Browser", TRUE, TRUE, TRUE);

    CloseServiceHandle(hScm);
}
