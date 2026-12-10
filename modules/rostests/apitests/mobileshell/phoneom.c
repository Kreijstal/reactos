/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Smoke test of the phone service through phoneom.dll on a device without a modem
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <winsvc.h>
#include <strsafe.h>
#include <telephony/phoneom.h>

#define PHONE_SERVICE       L"PhoneSvc"
#define PHONE_STOP_TIMEOUT  15000

typedef HRESULT (WINAPI *PFN_OPEN)(PPHONEOM_EVENT_CALLBACK, PVOID, HPHONEOM *);
typedef VOID (WINAPI *PFN_CLOSE)(HPHONEOM);
typedef HRESULT (WINAPI *PFN_GET_RADIO)(HPHONEOM, PPHONEOM_RADIO);
typedef HRESULT (WINAPI *PFN_GET_SUBSCRIBER)(HPHONEOM, PPHONEOM_SUBSCRIBER);

/* Registers the phone service as the mobile shell plugin does, if it is not yet */
static
SC_HANDLE
RegisterPhoneService(
    _In_ SC_HANDLE Manager,
    _Out_ BOOL *Created)
{
    WCHAR Path[MAX_PATH];
    SC_HANDLE Service;

    *Created = FALSE;
    Service = OpenServiceW(Manager, PHONE_SERVICE, SERVICE_ALL_ACCESS);
    if (Service)
        return Service;

    GetSystemDirectoryW(Path, ARRAYSIZE(Path));
    StringCchCatW(Path, ARRAYSIZE(Path), L"\\phonesvc.exe");
    Service = CreateServiceW(Manager, PHONE_SERVICE, L"Phone Service", SERVICE_ALL_ACCESS,
                             SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                             Path, NULL, NULL, NULL, NULL, NULL);
    *Created = (Service != NULL);
    return Service;
}

static
VOID
StopService(
    _In_ SC_HANDLE Service)
{
    SERVICE_STATUS Status;
    DWORD Waited;

    if (!ControlService(Service, SERVICE_CONTROL_STOP, &Status))
        return;

    for (Waited = 0; Waited < PHONE_STOP_TIMEOUT; Waited += 100)
    {
        if (QueryServiceStatus(Service, &Status) && Status.dwCurrentState == SERVICE_STOPPED)
            break;
        Sleep(100);
    }
    ok(Status.dwCurrentState == SERVICE_STOPPED, "The phone service is in state %lu\n", Status.dwCurrentState);
}

START_TEST(phoneom)
{
    PFN_OPEN Open;
    PFN_CLOSE Close;
    PFN_GET_RADIO GetRadio;
    PFN_GET_SUBSCRIBER GetSubscriber;
    PHONEOM_RADIO Radio;
    PHONEOM_SUBSCRIBER Subscriber;
    SERVICE_STATUS Status;
    SC_HANDLE Manager, Service;
    HPHONEOM Phone = NULL;
    HMODULE Module;
    BOOL Created, WasRunning;
    HRESULT hr;

    Module = LoadLibraryW(L"phoneom.dll");
    ok(Module != NULL, "phoneom.dll did not load, error %lu\n", GetLastError());
    if (!Module)
        return;

    Open = (PFN_OPEN)GetProcAddress(Module, "PhoneOmOpen");
    Close = (PFN_CLOSE)GetProcAddress(Module, "PhoneOmClose");
    GetRadio = (PFN_GET_RADIO)GetProcAddress(Module, "PhoneOmGetRadio");
    GetSubscriber = (PFN_GET_SUBSCRIBER)GetProcAddress(Module, "PhoneOmGetSubscriber");
    ok(Open && Close && GetRadio && GetSubscriber, "phoneom.dll lacks an export\n");
    if (!Open || !Close || !GetRadio || !GetSubscriber)
        goto Unload;

    ok(Open(NULL, NULL, NULL) == E_POINTER, "PhoneOmOpen accepted a NULL handle pointer\n");

    Manager = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    ok(Manager != NULL, "OpenSCManager failed with %lu\n", GetLastError());
    if (!Manager)
        goto Unload;

    Service = RegisterPhoneService(Manager, &Created);
    ok(Service != NULL, "The phone service could not be registered, error %lu\n", GetLastError());
    if (!Service)
        goto CloseManager;

    WasRunning = QueryServiceStatus(Service, &Status) && Status.dwCurrentState != SERVICE_STOPPED;

    /* phoneom starts the service itself when its pipe is not there */
    hr = Open(NULL, NULL, &Phone);
    ok(hr == S_OK, "PhoneOmOpen returned 0x%lx\n", hr);
    ok(QueryServiceStatus(Service, &Status) && Status.dwCurrentState == SERVICE_RUNNING,
       "The phone service is in state %lu\n", Status.dwCurrentState);

    if (SUCCEEDED(hr))
    {
        /* No test machine has a cellular modem: the service runs and says so */
        ZeroMemory(&Radio, sizeof(Radio));
        hr = GetRadio(Phone, &Radio);
        ok(hr == S_OK, "PhoneOmGetRadio returned 0x%lx\n", hr);
        ok(!Radio.Present, "A radio is present\n");
        ok(!Radio.PoweredOn, "The radio is powered on\n");

        hr = GetSubscriber(Phone, &Subscriber);
        ok(FAILED(hr), "PhoneOmGetSubscriber returned 0x%lx without a radio\n", hr);

        Close(Phone);
    }

    if (!WasRunning)
        StopService(Service);
    if (Created)
        ok(DeleteService(Service), "DeleteService failed with %lu\n", GetLastError());
    CloseServiceHandle(Service);

CloseManager:
    CloseServiceHandle(Manager);
Unload:
    FreeLibrary(Module);
}
