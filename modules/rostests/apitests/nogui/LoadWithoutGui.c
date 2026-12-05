/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DLLs that load and work without the Windows GUI subsystem
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * On a system without win32k (Nano Server) user32.dll and gdi32.dll cannot
 * be initialized, so COM and device installation must not load them unless
 * a window or a dialog is actually used.  This test executable imports
 * neither of them.
 */

#include <apitest.h>
#include <winreg.h>
#include <winuser.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <objbase.h>
#include <oleauto.h>
#include <winnetwk.h>

static
VOID
CheckNoGuiLoaded(
    _In_ PCSTR Context)
{
    ok(GetModuleHandleW(L"user32.dll") == NULL, "%s: user32.dll is loaded\n", Context);
    ok(GetModuleHandleW(L"gdi32.dll") == NULL, "%s: gdi32.dll is loaded\n", Context);
    ok(GetModuleHandleW(L"comctl32.dll") == NULL, "%s: comctl32.dll is loaded\n", Context);
}

static
VOID
TestCom(VOID)
{
    typedef HRESULT (WINAPI *PFN_COINITIALIZEEX)(LPVOID, DWORD);
    typedef VOID (WINAPI *PFN_COUNINITIALIZE)(VOID);
    typedef HRESULT (WINAPI *PFN_COCREATEGUID)(GUID *);
    typedef INT (WINAPI *PFN_STRINGFROMGUID2)(REFGUID, LPOLESTR, INT);
    typedef BSTR (WINAPI *PFN_SYSALLOCSTRING)(const OLECHAR *);
    typedef VOID (WINAPI *PFN_SYSFREESTRING)(BSTR);
    HMODULE hOle32, hCombase, hOleAut32;
    PFN_COINITIALIZEEX pCoInitializeEx;
    PFN_COUNINITIALIZE pCoUninitialize;
    PFN_COCREATEGUID pCoCreateGuid;
    PFN_STRINGFROMGUID2 pStringFromGUID2;
    PFN_SYSALLOCSTRING pSysAllocString;
    PFN_SYSFREESTRING pSysFreeString;
    WCHAR GuidString[40];
    GUID Guid;
    BSTR String;
    HRESULT hr;

    hCombase = LoadLibraryW(L"combase.dll");
    ok(hCombase != NULL, "combase.dll: error %lu\n", GetLastError());
    hOle32 = LoadLibraryW(L"ole32.dll");
    ok(hOle32 != NULL, "ole32.dll: error %lu\n", GetLastError());
    hOleAut32 = LoadLibraryW(L"oleaut32.dll");
    ok(hOleAut32 != NULL, "oleaut32.dll: error %lu\n", GetLastError());
    if (!hOle32 || !hOleAut32)
        return;
    CheckNoGuiLoaded("COM loaded");

    pCoInitializeEx = (PFN_COINITIALIZEEX)GetProcAddress(hOle32, "CoInitializeEx");
    pCoUninitialize = (PFN_COUNINITIALIZE)GetProcAddress(hOle32, "CoUninitialize");
    pCoCreateGuid = (PFN_COCREATEGUID)GetProcAddress(hOle32, "CoCreateGuid");
    pStringFromGUID2 = (PFN_STRINGFROMGUID2)GetProcAddress(hOle32, "StringFromGUID2");
    pSysAllocString = (PFN_SYSALLOCSTRING)GetProcAddress(hOleAut32, "SysAllocString");
    pSysFreeString = (PFN_SYSFREESTRING)GetProcAddress(hOleAut32, "SysFreeString");
    ok(pCoInitializeEx && pCoUninitialize && pCoCreateGuid && pStringFromGUID2 &&
       pSysAllocString && pSysFreeString, "missing COM exports\n");
    if (!pCoInitializeEx || !pCoUninitialize || !pCoCreateGuid || !pStringFromGUID2 ||
        !pSysAllocString || !pSysFreeString)
    {
        return;
    }

    /* A multithreaded apartment has no windows */
    hr = pCoInitializeEx(NULL, COINIT_MULTITHREADED);
    ok(hr == S_OK, "CoInitializeEx returned 0x%lx\n", hr);
    hr = pCoCreateGuid(&Guid);
    ok(hr == S_OK, "CoCreateGuid returned 0x%lx\n", hr);
    ok(pStringFromGUID2(&Guid, GuidString, ARRAYSIZE(GuidString)) == 39,
       "StringFromGUID2 failed\n");
    String = pSysAllocString(L"nogui");
    ok(String != NULL, "SysAllocString failed\n");
    pSysFreeString(String);
    if (SUCCEEDED(hr))
        pCoUninitialize();
    CheckNoGuiLoaded("COM used");
}

static
VOID
TestSetupApi(VOID)
{
    HDEVINFO DeviceInfoSet;
    SP_DEVINFO_DATA DeviceInfoData;
    DEVINST RootDevInst;
    HKEY hKey;
    CONFIGRET cr;

    /* What drvinst.exe does to find a device and its keys */
    DeviceInfoSet = SetupDiCreateDeviceInfoList(NULL, NULL);
    ok(DeviceInfoSet != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList: error %lu\n", GetLastError());
    if (DeviceInfoSet == INVALID_HANDLE_VALUE)
        return;

    DeviceInfoData.cbSize = sizeof(DeviceInfoData);
    ok(SetupDiOpenDeviceInfoW(DeviceInfoSet, L"HTREE\\ROOT\\0", NULL, 0, &DeviceInfoData),
       "SetupDiOpenDeviceInfoW: error %lu\n", GetLastError());

    cr = CM_Locate_DevNodeW(&RootDevInst, NULL, CM_LOCATE_DEVNODE_NORMAL);
    ok(cr == CR_SUCCESS, "CM_Locate_DevNodeW returned 0x%lx\n", cr);
    cr = CM_Open_DevNode_Key(RootDevInst, KEY_QUERY_VALUE, 0,
                             RegDisposition_OpenExisting, &hKey, CM_REGISTRY_HARDWARE);
    ok(cr == CR_SUCCESS || cr == CR_NO_SUCH_REGISTRY_KEY,
       "CM_Open_DevNode_Key returned 0x%lx\n", cr);
    if (cr == CR_SUCCESS)
        RegCloseKey(hKey);

    SetupDiDestroyDeviceInfoList(DeviceInfoSet);
    CheckNoGuiLoaded("SetupAPI used");
}

typedef DWORD (WINAPI *PFN_CLASS_INSTALLER)(DI_FUNCTION, HDEVINFO, PSP_DEVINFO_DATA);

static
VOID
TestClassInstaller(
    _In_ HMODULE hModule,
    _In_ PCSTR Name)
{
    PFN_CLASS_INSTALLER pClassInstaller;
    HDEVINFO DeviceInfoSet;
    DWORD Result;

    pClassInstaller = (PFN_CLASS_INSTALLER)GetProcAddress(hModule, Name);
    ok(pClassInstaller != NULL, "%s is not exported\n", Name);
    if (pClassInstaller == NULL)
        return;

    DeviceInfoSet = SetupDiCreateDeviceInfoList(NULL, NULL);
    ok(DeviceInfoSet != INVALID_HANDLE_VALUE, "SetupDiCreateDeviceInfoList: error %lu\n", GetLastError());
    if (DeviceInfoSet == INVALID_HANDLE_VALUE)
        return;

    /* An install function the class installer leaves to the default handler */
    Result = pClassInstaller(DIF_DESTROYPRIVATEDATA, DeviceInfoSet, NULL);
    ok(Result == ERROR_DI_DO_DEFAULT, "%s returned %lu\n", Name, Result);

    SetupDiDestroyDeviceInfoList(DeviceInfoSet);
}

static
VOID
TestClassInstallers(VOID)
{
    typedef LONG (WINAPI *PFN_COMDBOPEN)(HANDLE *);
    typedef LONG (WINAPI *PFN_COMDBCLOSE)(HANDLE);
    typedef LONG (WINAPI *PFN_COMDBGETCURRENTPORTUSAGE)(HANDLE, PBYTE, DWORD, DWORD, LPDWORD);
    PFN_COMDBOPEN pComDBOpen;
    PFN_COMDBCLOSE pComDBClose;
    PFN_COMDBGETCURRENTPORTUSAGE pComDBGetCurrentPortUsage;
    HMODULE hMsPorts, hSysSetup;
    HANDLE hComDB;
    DWORD MaxPortsReported;
    LONG Error;

    /* What setupapi does to call the class installers of the ports,
     * the hard disk controllers, the keyboards and the mice */
    hMsPorts = LoadLibraryW(L"msports.dll");
    ok(hMsPorts != NULL, "msports.dll: error %lu\n", GetLastError());
    hSysSetup = LoadLibraryW(L"syssetup.dll");
    ok(hSysSetup != NULL, "syssetup.dll: error %lu\n", GetLastError());
    CheckNoGuiLoaded("Class installers loaded");

    if (hMsPorts != NULL)
    {
        TestClassInstaller(hMsPorts, "PortsClassInstaller");

        /* The COM port database that numbers the serial ports */
        pComDBOpen = (PFN_COMDBOPEN)GetProcAddress(hMsPorts, "ComDBOpen");
        pComDBClose = (PFN_COMDBCLOSE)GetProcAddress(hMsPorts, "ComDBClose");
        pComDBGetCurrentPortUsage = (PFN_COMDBGETCURRENTPORTUSAGE)GetProcAddress(hMsPorts, "ComDBGetCurrentPortUsage");
        ok(pComDBOpen && pComDBClose && pComDBGetCurrentPortUsage, "missing ComDB exports\n");
        if (pComDBOpen && pComDBClose && pComDBGetCurrentPortUsage)
        {
            Error = pComDBOpen(&hComDB);
            ok(Error == ERROR_SUCCESS, "ComDBOpen returned %ld\n", Error);
            if (Error == ERROR_SUCCESS)
            {
                MaxPortsReported = 0;
                Error = pComDBGetCurrentPortUsage(hComDB, NULL, 0, 1 /* CDB_REPORT_BITS */, &MaxPortsReported);
                ok(Error == ERROR_SUCCESS, "ComDBGetCurrentPortUsage returned %ld\n", Error);
                ok(MaxPortsReported != 0, "MaxPortsReported is 0\n");
                pComDBClose(hComDB);
            }
        }
    }

    if (hSysSetup != NULL)
    {
        TestClassInstaller(hSysSetup, "HdcClassInstaller");
        TestClassInstaller(hSysSetup, "KeyboardClassInstaller");
        TestClassInstaller(hSysSetup, "MouseClassInstaller");
    }

    CheckNoGuiLoaded("Class installers used");
}

static
VOID
TestNetworking(VOID)
{
    typedef DWORD (WINAPI *PFN_WNETOPENENUMW)(DWORD, DWORD, DWORD, LPVOID, LPHANDLE);
    typedef DWORD (WINAPI *PFN_WNETCLOSEENUM)(HANDLE);
    PFN_WNETOPENENUMW pWNetOpenEnumW;
    PFN_WNETCLOSEENUM pWNetCloseEnum;
    HMODULE hMpr, hNetApi32;
    HANDLE hEnum;
    DWORD Error;

    /* What net.exe loads: the multiple provider router loads the network
     * providers when it loads (#1502: net.exe did not start at all) */
    hNetApi32 = LoadLibraryW(L"netapi32.dll");
    ok(hNetApi32 != NULL, "netapi32.dll: error %lu\n", GetLastError());
    hMpr = LoadLibraryW(L"mpr.dll");
    ok(hMpr != NULL, "mpr.dll: error %lu\n", GetLastError());
    if (!hMpr)
        return;
    CheckNoGuiLoaded("mpr loaded");

    pWNetOpenEnumW = (PFN_WNETOPENENUMW)GetProcAddress(hMpr, "WNetOpenEnumW");
    pWNetCloseEnum = (PFN_WNETCLOSEENUM)GetProcAddress(hMpr, "WNetCloseEnum");
    ok(pWNetOpenEnumW && pWNetCloseEnum, "missing WNet exports\n");
    if (!pWNetOpenEnumW || !pWNetCloseEnum)
        return;

    /* The connections of this logon session, as "net use" lists them */
    Error = pWNetOpenEnumW(RESOURCE_CONNECTED, RESOURCETYPE_ANY, 0, NULL, &hEnum);
    ok(Error == NO_ERROR || Error == ERROR_NO_NETWORK, "WNetOpenEnumW returned %lu\n", Error);
    if (Error == NO_ERROR)
        pWNetCloseEnum(hEnum);
    CheckNoGuiLoaded("mpr used");
}

START_TEST(LoadWithoutGui)
{
    /* setupapi.dll is imported by this test */
    CheckNoGuiLoaded("Start");
    TestCom();
    TestSetupApi();
    TestClassInstallers();
    TestNetworking();
}
