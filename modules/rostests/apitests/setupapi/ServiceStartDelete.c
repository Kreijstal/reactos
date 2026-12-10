/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests for the SPSVCINST_STARTSERVICE flag of AddService and for DelService
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The test registers this executable as the service it installs, started with
 * the extra argument "service". Not yet run on Windows.
 */

#include <apitest.h>
#include <winuser.h>
#include <winreg.h>
#include <winsvc.h>
#include <setupapi.h>
#include <strsafe.h>

#define TEST_SERVICE        L"RosSetupStartTest"
#define TEST_WAIT_MS        15000

static SERVICE_STATUS_HANDLE StatusHandle;
static HANDLE StopEvent;

static VOID
ReportStatus(
    _In_ DWORD State)
{
    SERVICE_STATUS Status;

    ZeroMemory(&Status, sizeof(Status));
    Status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    Status.dwCurrentState = State;
    Status.dwControlsAccepted = (State == SERVICE_RUNNING) ? SERVICE_ACCEPT_STOP : 0;
    SetServiceStatus(StatusHandle, &Status);
}

static DWORD WINAPI
ServiceHandler(
    _In_ DWORD Control,
    _In_ DWORD EventType,
    _In_ PVOID EventData,
    _In_ PVOID Context)
{
    if (Control == SERVICE_CONTROL_STOP)
    {
        ReportStatus(SERVICE_STOP_PENDING);
        SetEvent(StopEvent);
    }
    return NO_ERROR;
}

static VOID WINAPI
ServiceMain(
    _In_ DWORD Argc,
    _In_ PWSTR *Argv)
{
    StatusHandle = RegisterServiceCtrlHandlerExW(TEST_SERVICE, ServiceHandler, NULL);
    if (!StatusHandle)
        return;

    ReportStatus(SERVICE_RUNNING);
    WaitForSingleObject(StopEvent, TEST_WAIT_MS * 4);
    ReportStatus(SERVICE_STOPPED);
}

static VOID
RunAsService(VOID)
{
    SERVICE_TABLE_ENTRYW Table[] =
    {
        { TEST_SERVICE, ServiceMain },
        { NULL, NULL }
    };

    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    StartServiceCtrlDispatcherW(Table);
}

static BOOL
WriteInf(
    _In_ PCWSTR Path,
    _In_ PCSTR Text)
{
    HANDLE File;
    DWORD Written;
    BOOL Ok;

    File = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    Ok = WriteFile(File, Text, (DWORD)strlen(Text), &Written, NULL);
    CloseHandle(File);
    return Ok;
}

static DWORD
WaitForState(
    _In_ SC_HANDLE Manager,
    _In_ DWORD State)
{
    SERVICE_STATUS Status;
    SC_HANDLE Service;
    DWORD Waited;

    Service = OpenServiceW(Manager, TEST_SERVICE, SERVICE_QUERY_STATUS);
    if (!Service)
        return 0;

    Status.dwCurrentState = 0;
    for (Waited = 0; Waited < TEST_WAIT_MS; Waited += 100)
    {
        if (!QueryServiceStatus(Service, &Status) || Status.dwCurrentState == State)
            break;
        Sleep(100);
    }

    CloseServiceHandle(Service);
    return Status.dwCurrentState;
}

static BOOL
InstallSection(
    _In_ PCWSTR InfPath,
    _In_ PCWSTR Section)
{
    HINF Inf;
    BOOL Ret;

    Inf = SetupOpenInfFileW(InfPath, NULL, INF_STYLE_WIN4, NULL);
    ok(Inf != INVALID_HANDLE_VALUE, "SetupOpenInfFileW failed with %lu\n", GetLastError());
    if (Inf == INVALID_HANDLE_VALUE)
        return FALSE;

    SetLastError(0xdeadbeef);
    Ret = SetupInstallServicesFromInfSectionW(Inf, Section, 0);
    if (!Ret)
        trace("Installing %s failed with %lu\n", wine_dbgstr_w(Section), GetLastError());
    SetupCloseInfFile(Inf);
    return Ret;
}

START_TEST(ServiceStartDelete)
{
    WCHAR Exe[MAX_PATH], Short[MAX_PATH], InfPath[MAX_PATH];
    CHAR Inf[2048];
    SC_HANDLE Manager, Service;
    DWORD Waited;
    char **Argv;
    int Argc;

    Argc = winetest_get_mainargs(&Argv);
    if (Argc >= 3 && !strcmp(Argv[2], "service"))
    {
        RunAsService();
        return;
    }

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    ok(Manager != NULL, "OpenSCManager failed with %lu\n", GetLastError());
    if (!Manager)
        return;

    /* A leftover of an earlier run */
    Service = OpenServiceW(Manager, TEST_SERVICE, DELETE);
    if (Service)
    {
        DeleteService(Service);
        CloseServiceHandle(Service);
    }

    GetModuleFileNameW(NULL, Exe, ARRAYSIZE(Exe));
    if (!GetShortPathNameW(Exe, Short, ARRAYSIZE(Short)))
        StringCchCopyW(Short, ARRAYSIZE(Short), Exe);
    GetTempPathW(ARRAYSIZE(InfPath), InfPath);
    StringCchCatW(InfPath, ARRAYSIZE(InfPath), L"svcstart.inf");

    StringCbPrintfA(Inf, sizeof(Inf),
                    "[Version]\r\n"
                    "Signature=\"$Windows NT$\"\r\n"
                    "[Plain.Services]\r\n"
                    "AddService=" "RosSetupStartTest" ",,Test.Service\r\n"
                    "[Start.Services]\r\n"
                    "AddService=" "RosSetupStartTest" ",0x800,Test.Service\r\n"
                    "[Delete.Services]\r\n"
                    "DelService=" "RosSetupStartTest" ",0x200\r\n"
                    "[DeleteMissing.Services]\r\n"
                    "DelService=RosSetupNoSuchService\r\n"
                    "[Test.Service]\r\n"
                    "ServiceType=0x10\r\n"
                    "StartType=3\r\n"
                    "ErrorControl=0\r\n"
                    "ServiceBinary=\"%ls ServiceStartDelete service\"\r\n",
                    Short);
    ok(WriteInf(InfPath, Inf), "Writing %s failed with %lu\n", wine_dbgstr_w(InfPath), GetLastError());

    /* Without the flag the service is installed and left stopped */
    ok(InstallSection(InfPath, L"Plain.Services"), "Plain install failed\n");
    ok(WaitForState(Manager, SERVICE_STOPPED) == SERVICE_STOPPED, "The service is not stopped\n");

    /* With it, the service runs once the install returns */
    ok(InstallSection(InfPath, L"Start.Services"), "Install with SPSVCINST_STARTSERVICE failed\n");
    ok(WaitForState(Manager, SERVICE_RUNNING) == SERVICE_RUNNING, "The service did not start\n");

    /* A running service is started already */
    ok(InstallSection(InfPath, L"Start.Services"), "Install over the running service failed\n");
    ok(WaitForState(Manager, SERVICE_RUNNING) == SERVICE_RUNNING, "The service is not running\n");

    /* DelService with SPSVCINST_STOPSERVICE stops it and takes it away */
    ok(InstallSection(InfPath, L"Delete.Services"), "DelService failed\n");
    for (Waited = 0; Waited < TEST_WAIT_MS; Waited += 100)
    {
        Service = OpenServiceW(Manager, TEST_SERVICE, SERVICE_QUERY_STATUS);
        if (!Service)
            break;
        CloseServiceHandle(Service);
        Sleep(100);
    }
    ok(Service == NULL && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST,
       "The service is still there, error %lu\n", GetLastError());

    /* Deleting a service that does not exist succeeds */
    ok(InstallSection(InfPath, L"DeleteMissing.Services"), "DelService of a missing service failed\n");

    DeleteFileW(InfPath);
    CloseServiceHandle(Manager);
}
