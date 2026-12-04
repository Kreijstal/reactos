/*
 *  ReactOS kernel
 *  Copyright (C) 2005 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */
/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * FILE:             base/services/umpnpmgr/install.c
 * PURPOSE:          Device installer
 * PROGRAMMER:       Eric Kohl (eric.kohl@reactos.org)
 *                   Hervé Poussineau (hpoussin@reactos.org)
 *                   Colin Finck (colin@reactos.org)
 */

/* INCLUDES *****************************************************************/

#include "precomp.h"

#define NDEBUG
#include <debug.h>


/* GLOBALS ******************************************************************/

HANDLE hUserToken = NULL;
HANDLE hInstallEvent = NULL;
HANDLE hNoPendingInstalls = NULL;

/* Device-install event list */
HANDLE hDeviceInstallListMutex;
LIST_ENTRY DeviceInstallListHead;
HANDLE hDeviceInstallListNotEmpty;

/*
 * Devices created with CM_CREATE_DEVINST_DO_NOT_INSTALL: whoever created them
 * installs them (SetupDiRegisterDeviceInfo and then SetupDiInstallDevice or
 * UpdateDriverForPlugAndPlayDevices), so their arrival must not start a
 * second, concurrent installation here.
 */
typedef struct _DO_NOT_INSTALL_ENTRY
{
    LIST_ENTRY ListEntry;
    WCHAR DeviceInstance[MAX_DEVICE_ID_LEN];
} DO_NOT_INSTALL_ENTRY, *PDO_NOT_INSTALL_ENTRY;

static LIST_ENTRY DoNotInstallListHead = { &DoNotInstallListHead, &DoNotInstallListHead };
static RTL_CRITICAL_SECTION DoNotInstallListLock;

VOID
InitializeDoNotInstallList(VOID)
{
    RtlInitializeCriticalSection(&DoNotInstallListLock);
}

VOID
AddDoNotInstallDevice(
    _In_ PCWSTR DeviceInstance)
{
    PDO_NOT_INSTALL_ENTRY Entry;

    Entry = HeapAlloc(GetProcessHeap(), 0, sizeof(*Entry));
    if (Entry == NULL)
        return;
    lstrcpynW(Entry->DeviceInstance, DeviceInstance, ARRAYSIZE(Entry->DeviceInstance));

    RtlEnterCriticalSection(&DoNotInstallListLock);
    InsertTailList(&DoNotInstallListHead, &Entry->ListEntry);
    RtlLeaveCriticalSection(&DoNotInstallListLock);
}

/* Takes the device off the list: only its first arrival is skipped */
static
BOOL
TakeDoNotInstallDevice(
    _In_ PCWSTR DeviceInstance)
{
    PLIST_ENTRY ListEntry;
    PDO_NOT_INSTALL_ENTRY Entry;
    BOOL Found = FALSE;

    RtlEnterCriticalSection(&DoNotInstallListLock);
    for (ListEntry = DoNotInstallListHead.Flink;
         ListEntry != &DoNotInstallListHead;
         ListEntry = ListEntry->Flink)
    {
        Entry = CONTAINING_RECORD(ListEntry, DO_NOT_INSTALL_ENTRY, ListEntry);
        if (_wcsicmp(Entry->DeviceInstance, DeviceInstance) == 0)
        {
            RemoveEntryList(&Entry->ListEntry);
            HeapFree(GetProcessHeap(), 0, Entry);
            Found = TRUE;
            break;
        }
    }
    RtlLeaveCriticalSection(&DoNotInstallListLock);

    return Found;
}

DWORD
CreatePnpInstallEventSecurity(
    _Out_ PSECURITY_DESCRIPTOR *EventSd);

/* FUNCTIONS *****************************************************************/

/*
 * Installs a device without UI in our LocalSystem context, like the
 * server-side installation of Windows: drvinst.exe selects the best driver
 * in the INF directory and installs it, or marks the device as failed when
 * there is none.  It needs no window station, so it also works on systems
 * without the Windows GUI subsystem.
 */
static BOOL
InstallDeviceServerSide(
    _In_ PCWSTR DeviceInstance)
{
    WCHAR ApplicationName[MAX_PATH];
    PWSTR CommandLine;
    SIZE_T cchCommandLine;
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    DWORD ExitCode = ERROR_GEN_FAILURE;
    UINT cchSystemDirectory;

    cchSystemDirectory = GetSystemDirectoryW(ApplicationName, ARRAYSIZE(ApplicationName));
    if (cchSystemDirectory == 0 ||
        cchSystemDirectory + wcslen(L"\\drvinst.exe") >= ARRAYSIZE(ApplicationName))
    {
        DPRINT1("GetSystemDirectoryW failed with error %lu\n", GetLastError());
        return FALSE;
    }
    wcscat(ApplicationName, L"\\drvinst.exe");

    /* drvinst.exe "<device instance>" */
    cchCommandLine = wcslen(L"drvinst.exe \"\"") + wcslen(DeviceInstance) + 1;
    CommandLine = HeapAlloc(GetProcessHeap(), 0, cchCommandLine * sizeof(WCHAR));
    if (CommandLine == NULL)
        return FALSE;
    _swprintf(CommandLine, L"drvinst.exe \"%s\"", DeviceInstance);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    ZeroMemory(&ProcessInfo, sizeof(ProcessInfo));
    if (!CreateProcessW(ApplicationName, CommandLine, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        DPRINT1("CreateProcessW(%S) failed with error %lu\n", ApplicationName, GetLastError());
        HeapFree(GetProcessHeap(), 0, CommandLine);
        return FALSE;
    }
    HeapFree(GetProcessHeap(), 0, CommandLine);

    WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
    if (!GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode))
        ExitCode = GetLastError();

    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);

    if (ExitCode != ERROR_SUCCESS)
    {
        DPRINT1("drvinst.exe failed to install '%S' with error %lu\n", DeviceInstance, ExitCode);
        return FALSE;
    }

    return TRUE;
}

static BOOL
InstallDevice(PCWSTR DeviceInstance, BOOL ShowWizard)
{
    BOOL DeviceInstalled = FALSE;
    DWORD BytesWritten;
    DWORD Value;
    DWORD ErrCode;
    HANDLE hInstallEvent;
    HANDLE hPipe = INVALID_HANDLE_VALUE;
    LPVOID Environment = NULL;
    PROCESS_INFORMATION ProcessInfo;
    STARTUPINFOW StartupInfo;
    UUID RandomUuid;
    HKEY DeviceKey;
    SECURITY_ATTRIBUTES EventAttrs;
    PSECURITY_DESCRIPTOR EventSd;

    /* The following lengths are constant (see below), they cannot overflow */
    WCHAR CommandLine[116];
    WCHAR InstallEventName[73];
    WCHAR PipeName[74];
    WCHAR UuidString[39];

    DPRINT("InstallDevice(%S, %d)\n", DeviceInstance, ShowWizard);

    if (TakeDoNotInstallDevice(DeviceInstance))
    {
        DPRINT("Not installing %S: its creator does\n", DeviceInstance);
        return TRUE;
    }

    ZeroMemory(&ProcessInfo, sizeof(ProcessInfo));

    if (RegOpenKeyExW(hEnumKey,
                      DeviceInstance,
                      0,
                      KEY_QUERY_VALUE,
                      &DeviceKey) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(DeviceKey,
                             L"Class",
                             NULL,
                             NULL,
                             NULL,
                             NULL) == ERROR_SUCCESS)
        {
            DPRINT("No need to install: %S\n", DeviceInstance);
            RegCloseKey(DeviceKey);
            return TRUE;
        }

        BytesWritten = sizeof(DWORD);
        if (RegQueryValueExW(DeviceKey,
                             L"ConfigFlags",
                             NULL,
                             NULL,
                             (PBYTE)&Value,
                             &BytesWritten) == ERROR_SUCCESS)
        {
            if (Value & CONFIGFLAG_FAILEDINSTALL)
            {
                DPRINT("No need to install: %S\n", DeviceInstance);
                RegCloseKey(DeviceKey);
                return TRUE;
            }
        }

        RegCloseKey(DeviceKey);
    }

    DPRINT1("Installing: %S\n", DeviceInstance);

    /* Without the wizard there is nobody to ask: install server-side. The
     * client side (newdev's wizard, in the user's session) is only for the
     * devices that the user is to be asked about. */
    if (!ShowWizard)
        return InstallDeviceServerSide(DeviceInstance);

    /* Create a random UUID for the named pipe & event*/
    UuidCreate(&RandomUuid);
    _swprintf(UuidString, L"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        RandomUuid.Data1, RandomUuid.Data2, RandomUuid.Data3,
        RandomUuid.Data4[0], RandomUuid.Data4[1], RandomUuid.Data4[2],
        RandomUuid.Data4[3], RandomUuid.Data4[4], RandomUuid.Data4[5],
        RandomUuid.Data4[6], RandomUuid.Data4[7]);

    ErrCode = CreatePnpInstallEventSecurity(&EventSd);
    if (ErrCode != ERROR_SUCCESS)
    {
        DPRINT1("CreatePnpInstallEventSecurity failed with error %u\n", GetLastError());
        return FALSE;
    }

    /* Set up the security attributes for the event */
    EventAttrs.nLength = sizeof(SECURITY_ATTRIBUTES);
    EventAttrs.lpSecurityDescriptor = EventSd;
    EventAttrs.bInheritHandle = FALSE;

    /* Create the event */
    wcscpy(InstallEventName, L"Global\\PNP_Device_Install_Event_0.");
    wcscat(InstallEventName, UuidString);
    hInstallEvent = CreateEventW(&EventAttrs, TRUE, FALSE, InstallEventName);
    HeapFree(GetProcessHeap(), 0, EventSd);
    if (!hInstallEvent)
    {
        DPRINT1("CreateEventW('%ls') failed with error %lu\n", InstallEventName, GetLastError());
        goto cleanup;
    }

    /* Create the named pipe */
    wcscpy(PipeName, L"\\\\.\\pipe\\PNP_Device_Install_Pipe_0.");
    wcscat(PipeName, UuidString);
    hPipe = CreateNamedPipeW(PipeName, PIPE_ACCESS_OUTBOUND, PIPE_TYPE_BYTE, 1, 512, 512, 0, NULL);
    if (hPipe == INVALID_HANDLE_VALUE)
    {
        DPRINT1("CreateNamedPipeW failed with error %u\n", GetLastError());
        goto cleanup;
    }

    /* Launch rundll32 to call ClientSideInstallW */
    wcscpy(CommandLine, L"rundll32.exe newdev.dll,ClientSideInstall ");
    wcscat(CommandLine, PipeName);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);

    /* Device installation writes to privileged registry locations - the
     * driver key under HKLM\SYSTEM\CurrentControlSet\Control\Class and the
     * device's Enum key - which are not writable by the interactive user.
     * Impersonating the logged-on user (CreateProcessAsUserW) therefore made
     * SetupDiInstallDevice fail with ERROR_ACCESS_DENIED while opening the
     * Class key, which surfaced as a spurious ERROR_INVALID_HANDLE and left
     * hot-plugged devices (e.g. network adapters) uninstalled.
     *
     * Windows performs the installation in the SYSTEM context of the PnP
     * manager and only uses the user context for the new-hardware wizard UI.
     * ReactOS has no session-0 isolation, so running the installer with our
     * LocalSystem token still lets any wizard UI appear on the interactive
     * desktop while granting the privileges the installation requires. This
     * matches the SYSTEM context already used for boot-time and 2nd-stage
     * setup installs. */
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        DPRINT1("CreateProcessW failed with error %u\n", GetLastError());
        goto cleanup;
    }

    /* Wait for the function to connect to our pipe */
    if (!ConnectNamedPipe(hPipe, NULL))
    {
        if (GetLastError() != ERROR_PIPE_CONNECTED)
        {
            DPRINT1("ConnectNamedPipe failed with error %u\n", GetLastError());
            goto cleanup;
        }
    }

    /* Pass the data. The following output is partly compatible to Windows XP SP2 (researched using a modified newdev.dll to log this stuff) */
    Value = sizeof(InstallEventName);
    WriteFile(hPipe, &Value, sizeof(Value), &BytesWritten, NULL);
    WriteFile(hPipe, InstallEventName, Value, &BytesWritten, NULL);

    /* I couldn't figure out what the following value means under WinXP. It's usually 0 in my tests, but was also 5 once.
       Therefore the following line is entirely ReactOS-specific. We use the value here to pass the ShowWizard variable. */
    WriteFile(hPipe, &ShowWizard, sizeof(ShowWizard), &BytesWritten, NULL);

    Value = (wcslen(DeviceInstance) + 1) * sizeof(WCHAR);
    WriteFile(hPipe, &Value, sizeof(Value), &BytesWritten, NULL);
    WriteFile(hPipe, DeviceInstance, Value, &BytesWritten, NULL);

    /* Wait for newdev.dll to finish processing */
    WaitForSingleObject(ProcessInfo.hProcess, INFINITE);

    /* If the event got signalled, this is success */
    DeviceInstalled = WaitForSingleObject(hInstallEvent, 0) == WAIT_OBJECT_0;

cleanup:
    if (hInstallEvent)
        CloseHandle(hInstallEvent);

    if (hPipe != INVALID_HANDLE_VALUE)
        CloseHandle(hPipe);

    if (Environment)
        DestroyEnvironmentBlock(Environment);

    if (ProcessInfo.hProcess)
        CloseHandle(ProcessInfo.hProcess);

    if (ProcessInfo.hThread)
        CloseHandle(ProcessInfo.hThread);

    if (!DeviceInstalled)
    {
        DPRINT1("InstallDevice failed for DeviceInstance '%ws'\n", DeviceInstance);
    }

    return DeviceInstalled;
}


static LONG
ReadRegSzKey(
    IN HKEY hKey,
    IN LPCWSTR pszKey,
    OUT LPWSTR* pValue)
{
    LONG rc;
    DWORD dwType;
    DWORD cbData = 0;
    LPWSTR Value;

    if (!pValue)
        return ERROR_INVALID_PARAMETER;

    *pValue = NULL;
    rc = RegQueryValueExW(hKey, pszKey, NULL, &dwType, NULL, &cbData);
    if (rc != ERROR_SUCCESS)
        return rc;
    if (dwType != REG_SZ)
        return ERROR_FILE_NOT_FOUND;
    Value = HeapAlloc(GetProcessHeap(), 0, cbData + sizeof(WCHAR));
    if (!Value)
        return ERROR_NOT_ENOUGH_MEMORY;
    rc = RegQueryValueExW(hKey, pszKey, NULL, NULL, (LPBYTE)Value, &cbData);
    if (rc != ERROR_SUCCESS)
    {
        HeapFree(GetProcessHeap(), 0, Value);
        return rc;
    }
    /* NULL-terminate the string */
    Value[cbData / sizeof(WCHAR)] = '\0';

    *pValue = Value;
    return ERROR_SUCCESS;
}


BOOL
SetupIsActive(VOID)
{
    HKEY hKey = NULL;
    DWORD regType, active, size;
    LONG rc;
    BOOL ret = FALSE;

    rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\Setup", 0, KEY_QUERY_VALUE, &hKey);
    if (rc != ERROR_SUCCESS)
        goto cleanup;

    size = sizeof(DWORD);
    rc = RegQueryValueExW(hKey, L"SystemSetupInProgress", NULL, &regType, (LPBYTE)&active, &size);
    if (rc != ERROR_SUCCESS)
        goto cleanup;
    if (regType != REG_DWORD || size != sizeof(DWORD))
        goto cleanup;

    ret = (active != 0);

cleanup:
    if (hKey != NULL)
        RegCloseKey(hKey);

    DPRINT("System setup in progress? %S\n", ret ? L"YES" : L"NO");

    return ret;
}


/**
 * @brief
 * Creates a security descriptor for the PnP event
 * installation.
 *
 * @param[out] EventSd
 * A pointer to an allocated security descriptor
 * for the event.
 *
 * @return
 * ERROR_SUCCESS is returned if the function has
 * successfully created the descriptor, otherwise
 * a Win32 error code is returned.
 *
 * @remarks
 * Only admins and local system have full power
 * over this event as privileged users can install
 * devices on a system.
 */
DWORD
CreatePnpInstallEventSecurity(
    _Out_ PSECURITY_DESCRIPTOR *EventSd)
{
    DWORD ErrCode;
    PACL Dacl;
    ULONG DaclSize;
    SECURITY_DESCRIPTOR AbsoluteSd;
    ULONG Size = 0;
    PSECURITY_DESCRIPTOR RelativeSd = NULL;
    PSID SystemSid = NULL, AdminsSid = NULL;
    static SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};

    if (!AllocateAndInitializeSid(&NtAuthority,
                                  1,
                                  SECURITY_LOCAL_SYSTEM_RID,
                                  0, 0, 0, 0, 0, 0, 0,
                                  &SystemSid))
    {
        return GetLastError();
    }

    if (!AllocateAndInitializeSid(&NtAuthority,
                                  2,
                                  SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS,
                                  0, 0, 0, 0, 0, 0,
                                  &AdminsSid))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    /* Compute the size needed for the DACL and allocate it */
    DaclSize = sizeof(ACL) +
               sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(SystemSid) +
               sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(AdminsSid);

    Dacl = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, DaclSize);
    if (!Dacl)
    {
        ErrCode = ERROR_OUTOFMEMORY;
        goto Quit;
    }
    if (!InitializeAcl(Dacl, DaclSize, ACL_REVISION))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!AddAccessAllowedAce(Dacl,
                             ACL_REVISION,
                             EVENT_ALL_ACCESS,
                             SystemSid))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!AddAccessAllowedAce(Dacl,
                             ACL_REVISION,
                             EVENT_ALL_ACCESS,
                             AdminsSid))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!InitializeSecurityDescriptor(&AbsoluteSd, SECURITY_DESCRIPTOR_REVISION))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!SetSecurityDescriptorDacl(&AbsoluteSd, TRUE, Dacl, FALSE))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!SetSecurityDescriptorOwner(&AbsoluteSd, SystemSid, FALSE))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    if (!SetSecurityDescriptorGroup(&AbsoluteSd, AdminsSid, FALSE))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    /* Retrieve the size needed for the relative SD */
    if (MakeSelfRelativeSD(&AbsoluteSd, NULL, &Size) ||
        (GetLastError() != ERROR_INSUFFICIENT_BUFFER))
    {
        ErrCode = GetLastError();
        goto Quit;
    }

    /* Build the relative SD */
    RelativeSd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (RelativeSd == NULL)
    {
        ErrCode = ERROR_OUTOFMEMORY;
        goto Quit;
    }
    if (!MakeSelfRelativeSD(&AbsoluteSd, RelativeSd, &Size))
    {
        ErrCode = GetLastError();
        HeapFree(GetProcessHeap(), 0, RelativeSd);
        goto Quit;
    }

    *EventSd = RelativeSd;
    ErrCode = ERROR_SUCCESS;

Quit:
    if (SystemSid)
        FreeSid(SystemSid);

    if (AdminsSid)
        FreeSid(AdminsSid);

    if (Dacl)
        HeapFree(GetProcessHeap(), 0, Dacl);

    return ErrCode;
}


static BOOL
IsConsoleBoot(VOID)
{
    HKEY ControlKey = NULL;
    LPWSTR SystemStartOptions = NULL;
    LPWSTR CurrentOption, NextOption; /* Pointers into SystemStartOptions */
    BOOL ConsoleBoot = FALSE;
    LONG rc;

    rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control",
                       0,
                       KEY_QUERY_VALUE,
                       &ControlKey);
    if (rc != ERROR_SUCCESS)
        goto cleanup;

    rc = ReadRegSzKey(ControlKey, L"SystemStartOptions", &SystemStartOptions);
    if (rc != ERROR_SUCCESS)
        goto cleanup;

    /* Check for CONSOLE switch in SystemStartOptions */
    CurrentOption = SystemStartOptions;
    while (CurrentOption)
    {
        NextOption = wcschr(CurrentOption, L' ');
        if (NextOption)
            *NextOption = L'\0';
        if (_wcsicmp(CurrentOption, L"CONSOLE") == 0)
        {
            DPRINT("Found %S. Switching to console boot\n", CurrentOption);
            ConsoleBoot = TRUE;
            goto cleanup;
        }
        CurrentOption = NextOption ? NextOption + 1 : NULL;
    }

cleanup:
    if (ControlKey != NULL)
        RegCloseKey(ControlKey);
    HeapFree(GetProcessHeap(), 0, SystemStartOptions);
    return ConsoleBoot;
}


FORCEINLINE
BOOL
IsUISuppressionAllowed(VOID)
{
    /* Display the newdev.dll wizard UI only if it's allowed */
    return (g_IsUISuppressed || GetSuppressNewUIValue());
}


#define LIVE_BOOT_INSTALL_WORKERS 2

typedef struct _BOOT_INSTALL_DEVICE
{
    PCWSTR DeviceInstance;
    DWORD Depth;
} BOOT_INSTALL_DEVICE, *PBOOT_INSTALL_DEVICE;

typedef struct _BOOT_INSTALL_QUEUE
{
    PBOOT_INSTALL_DEVICE Devices;
    DWORD Count;
    DWORD Next;
    HANDLE Lock;
} BOOT_INSTALL_QUEUE, *PBOOT_INSTALL_QUEUE;

static VOID
InstallBootDevicesSerial(
    _In_ PWSTR DeviceList)
{
    PWSTR CurrentDevice;

    for (CurrentDevice = DeviceList;
         CurrentDevice[0] != UNICODE_NULL;
         CurrentDevice += lstrlenW(CurrentDevice) + 1)
    {
        InstallDevice(CurrentDevice, FALSE);
    }
}

static VOID
SortBootInstallDevices(
    _Inout_updates_(Count) PBOOT_INSTALL_DEVICE Devices,
    _In_ DWORD Count)
{
    DWORD i;

    for (i = 1; i < Count; i++)
    {
        DWORD j = i;
        BOOT_INSTALL_DEVICE Device = Devices[i];

        while ((j > 0) &&
               ((Devices[j - 1].Depth > Device.Depth) ||
                ((Devices[j - 1].Depth == Device.Depth) &&
                 (lstrcmpiW(Devices[j - 1].DeviceInstance, Device.DeviceInstance) > 0))))
        {
            Devices[j] = Devices[j - 1];
            j--;
        }

        Devices[j] = Device;
    }
}

static BOOL
BuildBootInstallDeviceList(
    _In_ PWSTR DeviceList,
    _Outptr_result_buffer_(*DeviceCount) PBOOT_INSTALL_DEVICE *Devices,
    _Out_ PDWORD DeviceCount)
{
    DWORD Count = 0;
    DWORD Index;
    PWSTR CurrentDevice;
    PBOOT_INSTALL_DEVICE DeviceArray;

    *Devices = NULL;
    *DeviceCount = 0;

    for (CurrentDevice = DeviceList;
         CurrentDevice[0] != UNICODE_NULL;
         CurrentDevice += lstrlenW(CurrentDevice) + 1)
    {
        Count++;
    }

    if (Count == 0)
        return TRUE;

    DeviceArray = HeapAlloc(GetProcessHeap(), 0, Count * sizeof(*DeviceArray));
    if (DeviceArray == NULL)
        return FALSE;

    Index = 0;
    for (CurrentDevice = DeviceList;
         CurrentDevice[0] != UNICODE_NULL;
         CurrentDevice += lstrlenW(CurrentDevice) + 1)
    {
        DWORD Depth;

        if (PNP_GetDepth(NULL, CurrentDevice, &Depth, 0) != CR_SUCCESS)
        {
            HeapFree(GetProcessHeap(), 0, DeviceArray);
            return FALSE;
        }

        DeviceArray[Index].DeviceInstance = CurrentDevice;
        DeviceArray[Index].Depth = Depth;
        Index++;
    }

    SortBootInstallDevices(DeviceArray, Count);

    *Devices = DeviceArray;
    *DeviceCount = Count;
    return TRUE;
}

static DWORD
WINAPI
BootInstallWorker(
    _In_ LPVOID Parameter)
{
    PBOOT_INSTALL_QUEUE Queue = Parameter;

    while (TRUE)
    {
        DWORD Index;

        WaitForSingleObject(Queue->Lock, INFINITE);
        Index = Queue->Next++;
        ReleaseMutex(Queue->Lock);

        if (Index >= Queue->Count)
            break;

        InstallDevice(Queue->Devices[Index].DeviceInstance, FALSE);
    }

    return ERROR_SUCCESS;
}

static VOID
InstallBootDeviceGroupParallel(
    _In_reads_(Count) PBOOT_INSTALL_DEVICE Devices,
    _In_ DWORD Count)
{
    BOOT_INSTALL_QUEUE Queue;
    HANDLE Threads[LIVE_BOOT_INSTALL_WORKERS];
    DWORD ThreadCount;
    DWORD i;

    if (Count <= 1)
    {
        if (Count == 1)
            InstallDevice(Devices[0].DeviceInstance, FALSE);
        return;
    }

    Queue.Devices = Devices;
    Queue.Count = Count;
    Queue.Next = 0;
    Queue.Lock = CreateMutexW(NULL, FALSE, NULL);
    if (Queue.Lock == NULL)
    {
        for (i = 0; i < Count; i++)
            InstallDevice(Devices[i].DeviceInstance, FALSE);
        return;
    }

    ThreadCount = min(Count, LIVE_BOOT_INSTALL_WORKERS);
    for (i = 0; i < ThreadCount; i++)
    {
        Threads[i] = CreateThread(NULL, 0, BootInstallWorker, &Queue, 0, NULL);
        if (Threads[i] == NULL)
            break;
    }

    if (i == 0)
    {
        CloseHandle(Queue.Lock);
        for (i = 0; i < Count; i++)
            InstallDevice(Devices[i].DeviceInstance, FALSE);
        return;
    }

    ThreadCount = i;
    WaitForMultipleObjects(ThreadCount, Threads, TRUE, INFINITE);

    for (i = 0; i < ThreadCount; i++)
        CloseHandle(Threads[i]);

    CloseHandle(Queue.Lock);
}

static VOID
InstallBootDevicesParallel(
    _In_ PWSTR DeviceList)
{
    PBOOT_INSTALL_DEVICE Devices;
    DWORD Count;
    DWORD Start;

    if (!BuildBootInstallDeviceList(DeviceList, &Devices, &Count))
    {
        InstallBootDevicesSerial(DeviceList);
        return;
    }

    Start = 0;
    while (Start < Count)
    {
        DWORD End = Start + 1;

        while ((End < Count) && (Devices[End].Depth == Devices[Start].Depth))
            End++;

        InstallBootDeviceGroupParallel(&Devices[Start], End - Start);
        Start = End;
    }

    HeapFree(GetProcessHeap(), 0, Devices);
}

static VOID
InstallBootDevices(
    _In_ PWSTR DeviceList)
{
    if (g_IsMiniNT)
        InstallBootDevicesParallel(DeviceList);
    else
        InstallBootDevicesSerial(DeviceList);
}


/* Loop to install all queued devices installations */
DWORD
WINAPI
DeviceInstallThread(LPVOID lpParameter)
{
    PLIST_ENTRY ListEntry;
    DeviceInstallParams* Params;

    UNREFERENCED_PARAMETER(lpParameter);

    // Step 1: install all drivers which were configured during the boot

    DPRINT("Step 1: Installing devices configured during the boot\n");

    PWSTR deviceList;

    while (TRUE)
    {
        ULONG devListSize;
        DWORD status = PNP_GetDeviceListSize(NULL, NULL, &devListSize, 0);
        if (status != CR_SUCCESS)
        {
            goto Step2;
        }

        deviceList = HeapAlloc(GetProcessHeap(), 0, devListSize * sizeof(WCHAR));
        if (!deviceList)
        {
            goto Step2;
        }

        status = PNP_GetDeviceList(NULL, NULL, deviceList, &devListSize, 0);
        if (status == CR_BUFFER_SMALL)
        {
            HeapFree(GetProcessHeap(), 0, deviceList);
        }
        else if (status != CR_SUCCESS)
        {
            DPRINT1("PNP_GetDeviceList failed with error %u\n", status);
            goto Cleanup;
        }
        else // status == CR_SUCCESS
        {
            break;
        }
    }

    InstallBootDevices(deviceList);

Cleanup:
    HeapFree(GetProcessHeap(), 0, deviceList);

    // Step 2: start the wait-loop for newly added devices
Step2:

    DPRINT("Step 2: Starting the wait-loop\n");

    WaitForSingleObject(hInstallEvent, INFINITE);

    /* Without the Windows GUI subsystem there is no desktop to show the
     * wizard on: every installation is server-side */
    BOOL showWizard = !SetupIsActive() && !IsConsoleBoot() &&
                      IsWindowsGuiSubsystemPresent();

    while (TRUE)
    {
        /* Dequeue the next oldest device-install event */
        WaitForSingleObject(hDeviceInstallListMutex, INFINITE);
        ListEntry = (IsListEmpty(&DeviceInstallListHead)
                        ? NULL : RemoveHeadList(&DeviceInstallListHead));
        ReleaseMutex(hDeviceInstallListMutex);

        if (ListEntry == NULL)
        {
            SetEvent(hNoPendingInstalls);
            WaitForSingleObject(hDeviceInstallListNotEmpty, INFINITE);
        }
        else
        {
            ResetEvent(hNoPendingInstalls);
            Params = CONTAINING_RECORD(ListEntry, DeviceInstallParams, ListEntry);
            InstallDevice(Params->DeviceIds, showWizard && !IsUISuppressionAllowed());
            HeapFree(GetProcessHeap(), 0, Params);
        }
    }

    return 0;
}
