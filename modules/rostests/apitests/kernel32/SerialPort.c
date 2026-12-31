/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test waiting, cancelling and timeouts of a serial port
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#include <winioctl.h>

/* Modem control register: the port receives what it sends */
#define MCR_LOOPBACK 0x10
#define CHUNK 16

#ifndef IOCTL_SERIAL_GET_MODEM_CONTROL
#define IOCTL_SERIAL_GET_MODEM_CONTROL CTL_CODE(FILE_DEVICE_SERIAL_PORT, 37, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif
#ifndef IOCTL_SERIAL_SET_MODEM_CONTROL
#define IOCTL_SERIAL_SET_MODEM_CONTROL CTL_CODE(FILE_DEVICE_SERIAL_PORT, 38, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

static WCHAR PortName[16];
static HANDLE Port;

static BOOL OpenPort(DWORD Flags)
{
    DCB Dcb = { sizeof(Dcb) };

    Port = CreateFileW(PortName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, Flags, NULL);
    if (Port == INVALID_HANDLE_VALUE)
        return FALSE;
    if (GetCommState(Port, &Dcb))
    {
        Dcb.BaudRate = CBR_115200;
        SetCommState(Port, &Dcb);
    }
    return TRUE;
}

static BOOL FindPort(void)
{
    UINT i;

    /* The first ones may belong to the debugger or to the output of this test */
    for (i = 9; i > 0; i--)
    {
        _snwprintf(PortName, ARRAYSIZE(PortName), L"\\\\.\\COM%u", i);
        if (OpenPort(FILE_FLAG_OVERLAPPED))
            return TRUE;
    }
    return FALSE;
}

static void SetTimeouts(DWORD Interval, DWORD Multiplier, DWORD Constant)
{
    COMMTIMEOUTS Timeouts = { Interval, Multiplier, Constant, 0, 0 };

    ok(SetCommTimeouts(Port, &Timeouts), "SetCommTimeouts: %lu\n", GetLastError());
}

static void Start(OVERLAPPED *Overlapped)
{
    ZeroMemory(Overlapped, sizeof(*Overlapped));
    Overlapped->hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
}

/* Returns the error code; a request that does not end is reported, and left alone */
static DWORD Finish(OVERLAPPED *Overlapped, DWORD Timeout, DWORD *Transferred)
{
    DWORD Error = ERROR_SUCCESS;

    *Transferred = 0xdead;
    if (WaitForSingleObject(Overlapped->hEvent, Timeout) != WAIT_OBJECT_0)
        return WAIT_TIMEOUT;
    if (!GetOverlappedResult(Port, Overlapped, Transferred, FALSE))
        Error = GetLastError();
    CloseHandle(Overlapped->hEvent);
    return Error;
}

static BOOL Send(const void *Data, DWORD Length)
{
    static OVERLAPPED Overlapped;
    DWORD Written, Error;

    Start(&Overlapped);
    WriteFile(Port, Data, Length, NULL, &Overlapped);
    Error = Finish(&Overlapped, 3000, &Written);
    return Error == ERROR_SUCCESS && Written == Length;
}

static DWORD WaitForInput(DWORD Count)
{
    COMSTAT Status = { 0 };
    DWORD Errors, i;

    for (i = 0; i < 300; i++)
    {
        ClearCommError(Port, &Errors, &Status);
        if (Status.cbInQue >= Count)
            break;
        Sleep(10);
    }
    return Status.cbInQue;
}

static BOOL SetLoopback(void)
{
    static OVERLAPPED Overlapped;
    DWORD Control = 0, Bytes, Error;
    BYTE Byte = 0x55;

    Start(&Overlapped);
    DeviceIoControl(Port, IOCTL_SERIAL_GET_MODEM_CONTROL, NULL, 0, &Control, sizeof(Control), NULL, &Overlapped);
    Error = Finish(&Overlapped, 3000, &Bytes);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    Control |= MCR_LOOPBACK;
    Start(&Overlapped);
    DeviceIoControl(Port, IOCTL_SERIAL_SET_MODEM_CONTROL, &Control, sizeof(Control), NULL, 0, NULL, &Overlapped);
    Error = Finish(&Overlapped, 3000, &Bytes);
    if (Error != ERROR_SUCCESS)
        return FALSE;

    PurgeComm(Port, PURGE_RXCLEAR);
    Send(&Byte, 1);
    if (WaitForInput(1) == 0)
        return FALSE;
    PurgeComm(Port, PURGE_RXCLEAR);
    return TRUE;
}

static void Test_Timeouts(void)
{
    static OVERLAPPED Read;
    static BYTE Buffer[10];
    DWORD Bytes, Error, Time;

    /* Nothing arrives */
    SetTimeouts(0, 10, 200);
    Start(&Read);
    Time = GetTickCount();
    ReadFile(Port, Buffer, sizeof(Buffer), NULL, &Read);
    Error = Finish(&Read, 5000, &Bytes);
    Time = GetTickCount() - Time;
    ok(Error == ERROR_SUCCESS && Bytes == 0, "Error %lu, %lu bytes\n", Error, Bytes);
    ok(Time >= 250, "The read ended after %lu ms\n", Time);

    /* Only what is there */
    SetTimeouts(MAXDWORD, 0, 0);
    Start(&Read);
    ReadFile(Port, Buffer, sizeof(Buffer), NULL, &Read);
    Error = Finish(&Read, 5000, &Bytes);
    ok(Error == ERROR_SUCCESS && Bytes == 0, "Error %lu, %lu bytes\n", Error, Bytes);

    /* The time between two bytes */
    SetTimeouts(400, 0, 0);
    ok(Send("ab", 2), "Send failed\n");
    ok(WaitForInput(2) == 2, "The two bytes did not arrive\n");
    Start(&Read);
    Time = GetTickCount();
    ReadFile(Port, Buffer, sizeof(Buffer), NULL, &Read);
    Error = Finish(&Read, 5000, &Bytes);
    Time = GetTickCount() - Time;
    ok(Error == ERROR_SUCCESS && Bytes == 2, "Error %lu, %lu bytes\n", Error, Bytes);
    ok(Time >= 350, "The read ended after %lu ms\n", Time);
}

static void Test_Events(void)
{
    static OVERLAPPED Wait, Wait2;
    static DWORD Events, Events2;
    DWORD Bytes, Error;
    BOOL Ret;

    /* No events to wait for */
    ok(SetCommMask(Port, 0), "SetCommMask: %lu\n", GetLastError());
    Start(&Wait);
    Ret = WaitCommEvent(Port, &Events, &Wait);
    Error = GetLastError();
    ok(!Ret && Error == ERROR_INVALID_PARAMETER, "WaitCommEvent returned %d, error %lu\n", Ret, Error);
    if (!Ret && Error == ERROR_IO_PENDING)
        return;

    /* An event before the wait counts */
    ok(SetCommMask(Port, EV_RXCHAR), "SetCommMask: %lu\n", GetLastError());
    ok(Send("x", 1), "Send failed\n");
    ok(WaitForInput(1) == 1, "The byte did not arrive\n");
    Sleep(50);
    Start(&Wait);
    Events = 0xdead;
    WaitCommEvent(Port, &Events, &Wait);
    Error = Finish(&Wait, 2000, &Bytes);
    ok(Error == ERROR_SUCCESS && Events == EV_RXCHAR, "Error %lu, events %lx\n", Error, Events);
    PurgeComm(Port, PURGE_RXCLEAR);
    if (Error == WAIT_TIMEOUT)
        return;

    /* New events end the wait for the old ones; there is only one wait */
    Start(&Wait);
    Events = 0xdead;
    Ret = WaitCommEvent(Port, &Events, &Wait);
    ok(!Ret && GetLastError() == ERROR_IO_PENDING, "WaitCommEvent returned %d, error %lu\n", Ret, GetLastError());
    Start(&Wait2);
    Ret = WaitCommEvent(Port, &Events2, &Wait2);
    Error = GetLastError();
    ok(!Ret && Error == ERROR_INVALID_PARAMETER, "WaitCommEvent returned %d, error %lu\n", Ret, Error);
    ok(SetCommMask(Port, EV_RXCHAR | EV_BREAK), "SetCommMask: %lu\n", GetLastError());
    Error = Finish(&Wait, 2000, &Bytes);
    ok(Error == ERROR_SUCCESS && Events == 0, "Error %lu, events %lx\n", Error, Events);
    if (Error == WAIT_TIMEOUT)
        return;

    Start(&Wait);
    WaitCommEvent(Port, &Events, &Wait);
    ok(CancelIo(Port), "CancelIo: %lu\n", GetLastError());
    Error = Finish(&Wait, 2000, &Bytes);
    ok(Error == ERROR_OPERATION_ABORTED, "Error %lu\n", Error);
}

static void Test_CancelRead(void)
{
    static OVERLAPPED Read[3];
    static BYTE Buffer[3][4];
    DWORD Bytes, Error, i;

    /* Without timeouts */
    SetTimeouts(0, 0, 0);
    for (i = 0; i < 3; i++)
    {
        Start(&Read[i]);
        ok(!ReadFile(Port, Buffer[i], sizeof(Buffer[i]), NULL, &Read[i]) && GetLastError() == ERROR_IO_PENDING,
           "%lu: ReadFile did not wait\n", i);
    }

    /* The first one gets the data, the others go on waiting */
    ok(Send("1234", 4), "Send failed\n");
    Error = Finish(&Read[0], 3000, &Bytes);
    ok(Error == ERROR_SUCCESS && Bytes == 4, "Error %lu, %lu bytes\n", Error, Bytes);
    ok(!memcmp(Buffer[0], "1234", 4), "Wrong data\n");
    ok(WaitForSingleObject(Read[1].hEvent, 50) == WAIT_TIMEOUT, "The second read ended\n");

    ok(PurgeComm(Port, PURGE_RXABORT), "PurgeComm: %lu\n", GetLastError());
    for (i = 1; i < 3; i++)
    {
        Error = Finish(&Read[i], 2000, &Bytes);
        ok(Error == ERROR_OPERATION_ABORTED, "%lu: error %lu\n", i, Error);
    }

    Start(&Read[0]);
    ReadFile(Port, Buffer[0], sizeof(Buffer[0]), NULL, &Read[0]);
    ok(CancelIo(Port), "CancelIo: %lu\n", GetLastError());
    Error = Finish(&Read[0], 2000, &Bytes);
    ok(Error == ERROR_OPERATION_ABORTED, "Error %lu\n", Error);
}

/* A new buffer size while the data goes over the end of the old buffer */
static void Test_BufferSize(void)
{
    static OVERLAPPED Read;
    static BYTE Data[CHUNK], Buffer[CHUNK];
    DWORD Bytes, Error, i, j, Wrong = 0;

    SetTimeouts(0, 0, 3000);
    for (i = 0; i < 4000 / CHUNK; i++)
    {
        if (!Send(Data, CHUNK))
            break;
        Start(&Read);
        ReadFile(Port, Buffer, CHUNK, NULL, &Read);
        Error = Finish(&Read, 5000, &Bytes);
        if (Error != ERROR_SUCCESS || Bytes != CHUNK)
            break;
    }
    ok(i == 4000 / CHUNK, "Stopped after %lu blocks\n", i);

    for (i = 0; i < 20; i++)
    {
        for (j = 0; j < CHUNK; j++)
            Data[j] = (BYTE)(i * CHUNK + j);
        Send(Data, CHUNK);
        if (WaitForInput((i + 1) * CHUNK) != (i + 1) * CHUNK)
            break;
    }
    ok(i == 20, "Stopped after %lu blocks\n", i);

    ok(SetupComm(Port, 16384, 16384), "SetupComm: %lu\n", GetLastError());
    ok(WaitForInput(20 * CHUNK) == 20 * CHUNK, "%lu bytes are left\n", WaitForInput(20 * CHUNK));
    for (i = 0; i < 20; i++)
    {
        Start(&Read);
        ReadFile(Port, Buffer, CHUNK, NULL, &Read);
        Error = Finish(&Read, 5000, &Bytes);
        if (Error != ERROR_SUCCESS || Bytes != CHUNK)
            break;
        for (j = 0; j < CHUNK; j++)
            Wrong += Buffer[j] != (BYTE)(i * CHUNK + j);
    }
    ok(i == 20 && Wrong == 0, "%lu blocks, %lu wrong bytes\n", i, Wrong);
}

/* A program that waits for data can be ended, and the port is free then */
static void Test_EndProcess(PCSTR Mode)
{
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH + 40];
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    HANDLE Ready;
    BOOL Opened = FALSE;
    DWORD Ret, i;

    Ready = CreateEventW(NULL, TRUE, FALSE, L"SerialPortTestReady");
    GetModuleFileNameA(NULL, Path, sizeof(Path));
    sprintf(CommandLine, "\"%s\" SerialPort %s %S", Path, Mode, PortName);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Info))
    {
        ok(0, "CreateProcess: %lu\n", GetLastError());
        CloseHandle(Ready);
        return;
    }
    ok(WaitForSingleObject(Ready, 10000) == WAIT_OBJECT_0, "%s: the child did not start\n", Mode);
    Sleep(300);
    ok(WaitForSingleObject(Info.hProcess, 0) == WAIT_TIMEOUT, "%s: the child did not wait\n", Mode);

    TerminateProcess(Info.hProcess, 0);
    Ret = WaitForSingleObject(Info.hProcess, 5000);
    ok(Ret == WAIT_OBJECT_0, "%s: the process did not end\n", Mode);
    for (i = 0; i < 20 && !Opened; i++)
    {
        Opened = OpenPort(FILE_FLAG_OVERLAPPED);
        if (!Opened)
            Sleep(100);
    }
    ok(Opened, "%s: the port is still in use: %lu\n", Mode, GetLastError());
    if (Opened)
        CloseHandle(Port);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
    CloseHandle(Ready);
}

static void Child(int argc, char **argv)
{
    HANDLE Ready;
    DWORD Bytes, Events;
    BYTE Byte;

    MultiByteToWideChar(CP_ACP, 0, argv[3], -1, PortName, ARRAYSIZE(PortName));
    if (!OpenPort(0))
        return;
    SetTimeouts(0, 0, 0);
    PurgeComm(Port, PURGE_RXCLEAR);
    SetCommMask(Port, EV_BREAK);
    Ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"SerialPortTestReady");
    SetEvent(Ready);
    if (!strcmp(argv[2], "read"))
        ReadFile(Port, &Byte, 1, &Bytes, NULL);
    else
        WaitCommEvent(Port, &Events, NULL);
}

START_TEST(SerialPort)
{
    char **argv;
    int argc = winetest_get_mainargs(&argv);

    if (argc >= 4)
    {
        Child(argc, argv);
        return;
    }

    if (!FindPort())
    {
        skip("There is no free serial port\n");
        return;
    }

    if (SetLoopback())
    {
        Test_Timeouts();
        Test_Events();
        Test_CancelRead();
        Test_BufferSize();
    }
    else
    {
        skip("The port has no loopback mode\n");
    }
    CloseHandle(Port);

    Test_EndProcess("read");
    Test_EndProcess("event");
}
