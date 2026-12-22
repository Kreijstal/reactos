/*
 * PROJECT:     ReactOS Serial Console Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A text console on a serial port, for systems without a screen
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Asks for a user name and a password on the serial port named by the
 * "Port" value of the service's Parameters key (COM2 by default; COM1 is
 * usually the kernel debugger's), logs the user on and runs cmd.exe on pipes.
 * The terminal on the other end is raw, so the service echoes the input and
 * does the line editing (Backspace, Ctrl+U) itself; Ctrl+C reaches cmd.exe
 * as a console control event.
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <winnls.h>
#include <winsvc.h>
#include <winreg.h>
#include <userenv.h>
#include <strsafe.h>

static HANDLE StopEvent;
static HANDLE Port = INVALID_HANDLE_VALUE;
static SERVICE_STATUS_HANDLE ServiceHandle;
static SERVICE_STATUS ServiceStatus;

static void
Log(const char *Format, ...)
{
    char Buffer[256];
    va_list Args;

    va_start(Args, Format);
    StringCbVPrintfA(Buffer, sizeof(Buffer), Format, Args);
    va_end(Args);
    OutputDebugStringA(Buffer);
}

/*
 * The port is opened for overlapped I/O: the shell output thread writes while
 * the console thread waits in a read, and on a synchronous handle the I/O
 * manager would serialize the two, starving the writer.
 */
static BOOL
PortIo(BOOL Write, PVOID Buffer, DWORD Length, PDWORD Done)
{
    OVERLAPPED Ov;
    BOOL Ok;

    ZeroMemory(&Ov, sizeof(Ov));
    Ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!Ov.hEvent)
        return FALSE;
    if (Write)
        Ok = WriteFile(Port, Buffer, Length, NULL, &Ov);
    else
        Ok = ReadFile(Port, Buffer, Length, NULL, &Ov);
    if (Ok || GetLastError() == ERROR_IO_PENDING)
        Ok = GetOverlappedResult(Port, &Ov, Done, TRUE);
    CloseHandle(Ov.hEvent);
    return Ok;
}

static void
PortWrite(const char *Text, DWORD Length)
{
    DWORD Written;
    PortIo(TRUE, (PVOID)Text, Length, &Written);
}

static void
PortPrint(const char *Text)
{
    PortWrite(Text, (DWORD)strlen(Text));
}

/* Reads one line with echo (or with '*' for a password); FALSE on error */
static BOOL
PortReadLine(char *Line, DWORD Size, BOOL Secret, HANDLE Watch)
{
    DWORD n = 0, Read;
    char ch;

    for (;;)
    {
        if (!PortIo(FALSE, &ch, 1, &Read))
            return FALSE;
        if (Read == 0)
        {
            if (WaitForSingleObject(StopEvent, 0) == WAIT_OBJECT_0)
                return FALSE;
            /* The shell went away while waiting for input */
            if (Watch && WaitForSingleObject(Watch, 0) == WAIT_OBJECT_0)
                return FALSE;
            continue;
        }
        if (ch == '\r' || ch == '\n')
        {
            PortPrint("\r\n");
            Line[n] = 0;
            return TRUE;
        }
        if (ch == '\b' || ch == 0x7f)
        {
            if (n)
            {
                n--;
                PortPrint("\b \b");
            }
        }
        else if (ch == 0x15) /* Ctrl+U */
        {
            while (n)
            {
                n--;
                PortPrint("\b \b");
            }
        }
        else if ((BYTE)ch >= ' ' && n < Size - 1)
        {
            Line[n++] = ch;
            PortWrite(Secret ? "*" : &ch, 1);
        }
    }
}

typedef struct _SESSION
{
    HANDLE Process;
    DWORD ProcessId;
    HANDLE StdinWrite;
    HANDLE StdoutRead;
} SESSION;

static DWORD WINAPI
OutputThread(LPVOID Param)
{
    SESSION *s = Param;
    char Buffer[1024];
    DWORD Read;

    while (ReadFile(s->StdoutRead, Buffer, sizeof(Buffer), &Read, NULL) && Read)
        PortWrite(Buffer, Read);
    return 0;
}

static BOOL
RunShell(HANDLE Token, LPWSTR UserName)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE InRead, OutWrite, Thread;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR CmdPath[MAX_PATH], CmdLine[] = L"cmd.exe", ProfileDir[MAX_PATH];
    DWORD ProfileDirLen = ARRAYSIZE(ProfileDir);
    PVOID Environment = NULL;
    PROFILEINFOW Profile;
    SESSION s;
    char Line[1024];
    DWORD Written;
    BOOL Ok;

    if (!GetSystemDirectoryW(CmdPath, MAX_PATH - 8))
        return FALSE;
    StringCchCatW(CmdPath, ARRAYSIZE(CmdPath), L"\\cmd.exe");

    ZeroMemory(&s, sizeof(s));
    if (!CreatePipe(&InRead, &s.StdinWrite, &sa, 0))
        return FALSE;
    if (!CreatePipe(&s.StdoutRead, &OutWrite, &sa, 0))
    {
        CloseHandle(InRead);
        CloseHandle(s.StdinWrite);
        return FALSE;
    }
    SetHandleInformation(s.StdinWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(s.StdoutRead, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&Profile, sizeof(Profile));
    Profile.dwSize = sizeof(Profile);
    Profile.dwFlags = PI_NOUI;
    Profile.lpUserName = UserName;
    if (!LoadUserProfileW(Token, &Profile))
        Profile.hProfile = NULL;
    if (!GetUserProfileDirectoryW(Token, ProfileDir, &ProfileDirLen))
        GetSystemDirectoryW(ProfileDir, ARRAYSIZE(ProfileDir));
    CreateEnvironmentBlock(&Environment, Token, FALSE);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = InRead;
    si.hStdOutput = OutWrite;
    si.hStdError = OutWrite;
    Ok = CreateProcessAsUserW(Token, CmdPath, CmdLine, NULL, NULL, TRUE,
                              CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP |
                              CREATE_UNICODE_ENVIRONMENT,
                              Environment, ProfileDir, &si, &pi);
    if (Environment)
        DestroyEnvironmentBlock(Environment);
    CloseHandle(InRead);
    CloseHandle(OutWrite);
    if (!Ok)
    {
        CloseHandle(s.StdinWrite);
        CloseHandle(s.StdoutRead);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    s.Process = pi.hProcess;
    s.ProcessId = pi.dwProcessId;

    Thread = CreateThread(NULL, 0, OutputThread, &s, 0, NULL);

    /* Feed cmd.exe line by line until it exits */
    while (WaitForSingleObject(s.Process, 0) == WAIT_TIMEOUT)
    {
        if (!PortReadLine(Line, sizeof(Line) - 2, FALSE, s.Process))
        {
            TerminateProcess(s.Process, 1);
            break;
        }
        StringCbCatA(Line, sizeof(Line), "\r\n");
        if (!WriteFile(s.StdinWrite, Line, (DWORD)strlen(Line), &Written, NULL))
            break;
    }

    CloseHandle(s.StdinWrite);
    WaitForSingleObject(s.Process, 5000);
    if (Thread)
    {
        WaitForSingleObject(Thread, 5000);
        CloseHandle(Thread);
    }
    CloseHandle(s.StdoutRead);
    CloseHandle(s.Process);
    if (Profile.hProfile)
        UnloadUserProfile(Token, Profile.hProfile);
    return TRUE;
}

static BOOL
OpenPort(void)
{
    WCHAR Name[32] = L"COM2", Path[48];
    DWORD Size = sizeof(Name) - sizeof(WCHAR), Type;
    DCB Dcb;
    COMMTIMEOUTS Timeouts;
    HKEY Key;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\sercon\\Parameters",
                      0, KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS)
    {
        if (RegQueryValueExW(Key, L"Port", NULL, &Type, (LPBYTE)Name, &Size) != ERROR_SUCCESS ||
            Type != REG_SZ)
        {
            StringCbCopyW(Name, sizeof(Name), L"COM2");
        }
        RegCloseKey(Key);
    }
    StringCbPrintfW(Path, sizeof(Path), L"\\\\.\\%s", Name);

    Port = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, NULL);
    if (Port == INVALID_HANDLE_VALUE)
    {
        static BOOL Logged = FALSE;
        if (!Logged)
            Log("sercon: cannot open %S (%lu), waiting for it\n", Name, GetLastError());
        Logged = TRUE;
        return FALSE;
    }
    Log("sercon: serial console on %S\n", Name);

    ZeroMemory(&Dcb, sizeof(Dcb));
    Dcb.DCBlength = sizeof(Dcb);
    if (GetCommState(Port, &Dcb))
    {
        Dcb.BaudRate = CBR_115200;
        Dcb.ByteSize = 8;
        Dcb.Parity = NOPARITY;
        Dcb.StopBits = ONESTOPBIT;
        Dcb.fBinary = TRUE;
        Dcb.fOutxCtsFlow = FALSE;
        Dcb.fOutxDsrFlow = FALSE;
        Dcb.fDtrControl = DTR_CONTROL_ENABLE;
        Dcb.fRtsControl = RTS_CONTROL_ENABLE;
        Dcb.fOutX = Dcb.fInX = FALSE;
        SetCommState(Port, &Dcb);
    }
    /* Reads return after a second without input, to notice a stop */
    ZeroMemory(&Timeouts, sizeof(Timeouts));
    Timeouts.ReadIntervalTimeout = MAXDWORD;
    Timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
    Timeouts.ReadTotalTimeoutConstant = 1000;
    SetCommTimeouts(Port, &Timeouts);
    return TRUE;
}

static DWORD WINAPI
ConsoleThread(LPVOID Param)
{
    char User[128], Password[128];
    WCHAR WUser[128], WPassword[128], ComputerName[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD Size;
    HANDLE Token;
    char Banner[256];

    UNREFERENCED_PARAMETER(Param);

    Size = ARRAYSIZE(ComputerName);
    if (!GetComputerNameW(ComputerName, &Size))
        StringCbCopyW(ComputerName, sizeof(ComputerName), L"ReactOS");

    while (WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
    {
        StringCbPrintfA(Banner, sizeof(Banner), "\r\nReactOS serial console on %S\r\n\r\nlogin: ",
                        ComputerName);
        PortPrint(Banner);
        if (!PortReadLine(User, sizeof(User), FALSE, NULL))
            continue;
        if (!User[0])
            continue;
        PortPrint("password: ");
        if (!PortReadLine(Password, sizeof(Password), TRUE, NULL))
            continue;

        MultiByteToWideChar(CP_ACP, 0, User, -1, WUser, ARRAYSIZE(WUser));
        MultiByteToWideChar(CP_ACP, 0, Password, -1, WPassword, ARRAYSIZE(WPassword));
        SecureZeroMemory(Password, sizeof(Password));

        if (!LogonUserW(WUser, L".", WPassword, LOGON32_LOGON_INTERACTIVE,
                        LOGON32_PROVIDER_DEFAULT, &Token))
        {
            SecureZeroMemory(WPassword, sizeof(WPassword));
            Sleep(2000);
            PortPrint("Logon failed.\r\n");
            continue;
        }
        SecureZeroMemory(WPassword, sizeof(WPassword));

        if (!RunShell(Token, WUser))
            PortPrint("Could not start cmd.exe.\r\n");
        CloseHandle(Token);
    }
    return 0;
}

static DWORD WINAPI
ServiceHandler(DWORD Control, DWORD EventType, LPVOID EventData, LPVOID Context)
{
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(EventData);
    UNREFERENCED_PARAMETER(Context);

    switch (Control)
    {
        case SERVICE_CONTROL_STOP:
        case SERVICE_CONTROL_SHUTDOWN:
            ServiceStatus.dwCurrentState = SERVICE_STOP_PENDING;
            ServiceStatus.dwControlsAccepted = 0;
            SetServiceStatus(ServiceHandle, &ServiceStatus);
            SetEvent(StopEvent);
            return NO_ERROR;
        case SERVICE_CONTROL_INTERROGATE:
            return NO_ERROR;
        default:
            return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static VOID WINAPI
ServiceMain(DWORD Argc, LPWSTR *Argv)
{
    HANDLE Thread;

    UNREFERENCED_PARAMETER(Argc);
    UNREFERENCED_PARAMETER(Argv);

    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    ServiceHandle = RegisterServiceCtrlHandlerExW(L"sercon", ServiceHandler, NULL);
    if (!ServiceHandle)
        return;

    ServiceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    ServiceStatus.dwCurrentState = SERVICE_RUNNING;
    ServiceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(ServiceHandle, &ServiceStatus);

    /* The port may be installed by Plug and Play after the service starts */
    while (!OpenPort())
    {
        if (WaitForSingleObject(StopEvent, 5000) != WAIT_TIMEOUT)
            break;
    }

    if (Port != INVALID_HANDLE_VALUE)
    {
        Thread = CreateThread(NULL, 0, ConsoleThread, NULL, 0, NULL);
        WaitForSingleObject(StopEvent, INFINITE);
        if (Thread)
        {
            WaitForSingleObject(Thread, 5000);
            CloseHandle(Thread);
        }
        CloseHandle(Port);
    }

    ServiceStatus.dwCurrentState = SERVICE_STOPPED;
    ServiceStatus.dwControlsAccepted = 0;
    SetServiceStatus(ServiceHandle, &ServiceStatus);
}

int
wmain(int argc, WCHAR **argv)
{
    static SERVICE_TABLE_ENTRYW ServiceTable[] =
    {
        { L"sercon", ServiceMain },
        { NULL, NULL }
    };

    UNREFERENCED_PARAMETER(argc);
    UNREFERENCED_PARAMETER(argv);

    StartServiceCtrlDispatcherW(ServiceTable);
    return 0;
}
