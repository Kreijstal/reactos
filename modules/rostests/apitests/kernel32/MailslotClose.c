/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for waiting reads of a mailslot: messages, timeouts, cancelling and closing
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <ndk/iofuncs.h>

#define SLOT    L"\\\\.\\mailslot\\reactos_close"
#define ROUNDS  20000

static HANDLE OpenSlot(PCWSTR Name)
{
    return CreateFileW(Name, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

/* A server handle whose reads don't block the caller */
static HANDLE CreateAsync(PLARGE_INTEGER Timeout, ULONG MaxSize)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\??\\mailslot\\reactos_close");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE Slot = NULL;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateMailslotFile(&Slot, GENERIC_READ | SYNCHRONIZE, &Attributes, &Io, 0, 0, MaxSize, Timeout);
    ok(Status == STATUS_SUCCESS, "0x%lx\n", Status);
    return NT_SUCCESS(Status) ? Slot : NULL;
}

static VOID TestRoot(VOID)
{
    BYTE Buffer[16];
    DWORD Done;
    HANDLE Root;
    DWORD Timeout = 0;

    Root = CreateFileW(L"\\\\.\\mailslot\\", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, 0, NULL);
    if (Root == INVALID_HANDLE_VALUE)
    {
        skip("No root, error %lu\n", GetLastError());
        return;
    }
    ok(!ReadFile(Root, Buffer, sizeof(Buffer), &Done, NULL), "Read from the root\n");
    ok(!WriteFile(Root, Buffer, sizeof(Buffer), &Done, NULL), "Written to the root\n");
    ok(!SetMailslotInfo(Root, 5), "The root has a timeout\n");
    ok(!GetMailslotInfo(Root, NULL, NULL, NULL, &Timeout), "The root has a timeout\n");
    ok(!DeviceIoControl(Root, CTL_CODE(FILE_DEVICE_MAILSLOT, 77, METHOD_BUFFERED, FILE_ANY_ACCESS), NULL, 0,
                        Buffer, sizeof(Buffer), &Done, NULL), "Unknown request done\n");
    CloseHandle(Root);
}

static VOID TestTimeout(VOID)
{
    FILE_MAILSLOT_SET_INFORMATION Info;
    IO_STATUS_BLOCK Io;
    HANDLE Slot, Client;
    BYTE Buffer[16];
    DWORD Done, Timeout = 0, Start;
    NTSTATUS Status;

    Slot = CreateMailslotW(SLOT, 0, 0, NULL);
    ok(Slot != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    ok(SetMailslotInfo(Slot, 300), "error %lu\n", GetLastError());
    ok(GetMailslotInfo(Slot, NULL, NULL, NULL, &Timeout), "error %lu\n", GetLastError());
    ok(Timeout == 300, "Timeout %lu\n", Timeout);
    Start = GetTickCount();
    ok(!ReadFile(Slot, Buffer, sizeof(Buffer), &Done, NULL), "Read from an empty mailslot\n");
    ok(GetLastError() == ERROR_SEM_TIMEOUT, "error %lu\n", GetLastError());
    Start = GetTickCount() - Start;
    ok(Start >= 250 && Start < 5000, "%lu ms\n", Start);

    Info.ReadTimeout = (PLARGE_INTEGER)(ULONG_PTR)0x10;
    Status = NtSetInformationFile(Slot, &Io, &Info, sizeof(Info), FileMailslotSetInformation);
    ok(Status == STATUS_ACCESS_VIOLATION, "0x%lx\n", Status);
    Info.ReadTimeout = (PLARGE_INTEGER)((ULONG_PTR)-1 & ~(ULONG_PTR)0xFFFF);
    Status = NtSetInformationFile(Slot, &Io, &Info, sizeof(Info), FileMailslotSetInformation);
    ok(Status == STATUS_ACCESS_VIOLATION, "0x%lx\n", Status);
    CloseHandle(Slot);

    Slot = CreateMailslotW(SLOT, 8, 0, NULL);
    ok(Slot != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    Client = OpenSlot(SLOT);
    ok(Client != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    ok(WriteFile(Client, Buffer, 8, &Done, NULL), "error %lu\n", GetLastError());
    ok(!WriteFile(Client, Buffer, 9, &Done, NULL), "A message that is too long\n");
    CloseHandle(Client);
    CloseHandle(Slot);
}

static VOID TestClose(VOID)
{
    IO_STATUS_BLOCK Io[3];
    BYTE Buffer[3][16];
    HANDLE Slot, Client, Event[3];
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    DWORD Done, Wait;
    ULONG i;

    /* No timeout: the reads wait forever */
    Slot = CreateAsync(NULL, 0);
    Client = OpenSlot(SLOT);
    ok(Client != INVALID_HANDLE_VALUE, "error %lu\n", GetLastError());
    for (i = 0; i < 3; i++)
    {
        Event[i] = CreateEventW(NULL, TRUE, FALSE, NULL);
        Io[i].Status = 0xdeadbeef;
        Status = NtReadFile(Slot, Event[i], NULL, NULL, &Io[i], Buffer[i], i ? sizeof(Buffer[i]) : 2, NULL, NULL);
        ok(Status == STATUS_PENDING, "%lu: 0x%lx\n", i, Status);
    }

    /* The first one is too small, the second one gets the message */
    ok(WriteFile(Client, "data", 4, &Done, NULL), "error %lu\n", GetLastError());
    Wait = WaitForSingleObject(Event[0], 2000);
    ok(Wait == WAIT_OBJECT_0 && Io[0].Status == STATUS_BUFFER_TOO_SMALL, "%lu, 0x%lx\n", Wait, Io[0].Status);
    Wait = WaitForSingleObject(Event[1], 2000);
    ok(Wait == WAIT_OBJECT_0 && Io[1].Status == STATUS_SUCCESS && Io[1].Information == 4, "%lu, 0x%lx\n", Wait, Io[1].Status);
    ok(!memcmp(Buffer[1], "data", 4), "Wrong data\n");
    ok(WaitForSingleObject(Event[2], 50) == WAIT_TIMEOUT, "The third read is done\n");

    /* Without the server, the mailslot is gone */
    CloseHandle(Slot);
    Wait = WaitForSingleObject(Event[2], 2000);
    ok(Wait == WAIT_OBJECT_0, "The read still waits for a mailslot that is closed\n");
    ok(!NT_SUCCESS(Io[2].Status), "0x%lx\n", Io[2].Status);
    ok(!WriteFile(Client, "data", 4, &Done, NULL), "Written to a closed mailslot\n");
    ok(OpenSlot(SLOT) == INVALID_HANDLE_VALUE, "The closed mailslot can be opened\n");
    Slot = CreateMailslotW(SLOT, 0, 0, NULL);
    ok(Slot != INVALID_HANDLE_VALUE, "The name is still in use, error %lu\n", GetLastError());
    CloseHandle(Slot);
    CloseHandle(Client);

    /* A timer must not outlive its read and the mailslot */
    Timeout.QuadPart = -300000;
    for (i = 0; i < 300; i++)
    {
        Slot = CreateAsync(&Timeout, 0);
        if (!Slot)
            break;
        ResetEvent(Event[0]);
        Status = NtReadFile(Slot, Event[0], NULL, NULL, &Io[0], Buffer[0], sizeof(Buffer[0]), NULL, NULL);
        ok(Status == STATUS_PENDING, "%lu: 0x%lx\n", i, Status);
        if (i % 3 == 0)
            Sleep(30);
        if (i % 2)
            NtCancelIoFile(Slot, &Io[1]);
        CloseHandle(Slot);
        Wait = WaitForSingleObject(Event[0], 2000);
        ok(Wait == WAIT_OBJECT_0, "%lu: the read still waits\n", i);
        if (Wait != WAIT_OBJECT_0)
            break;
    }
    Sleep(200);
    for (i = 0; i < 3; i++)
        CloseHandle(Event[i]);
}

static HANDLE Ping, Pong;

static DWORD WINAPI Echo(PVOID Context)
{
    HANDLE Out = OpenSlot(L"\\\\.\\mailslot\\reactos_pong");
    DWORD Value, Done, i;

    for (i = 0; i < ROUNDS; i++)
    {
        if (!ReadFile(Ping, &Value, sizeof(Value), &Done, NULL))
        {
            ok(0, "Round %lu: no ping, error %lu\n", i, GetLastError());
            break;
        }
        WriteFile(Out, &Value, sizeof(Value), &Done, NULL);
    }
    CloseHandle(Out);
    return 0;
}

/* No message may be missed by the one who starts to wait for it */
static VOID TestPingPong(VOID)
{
    HANDLE Thread, Out;
    DWORD Value, Done, i;

    Ping = CreateMailslotW(L"\\\\.\\mailslot\\reactos_ping", 0, 3000, NULL);
    Pong = CreateMailslotW(L"\\\\.\\mailslot\\reactos_pong", 0, 3000, NULL);
    Out = OpenSlot(L"\\\\.\\mailslot\\reactos_ping");
    Thread = CreateThread(NULL, 0, Echo, NULL, 0, NULL);
    for (i = 0; i < ROUNDS; i++)
    {
        WriteFile(Out, &i, sizeof(i), &Done, NULL);
        if (!ReadFile(Pong, &Value, sizeof(Value), &Done, NULL))
        {
            ok(0, "Round %lu: no pong, error %lu\n", i, GetLastError());
            break;
        }
        if (Value != i)
        {
            ok(0, "Round %lu: pong %lu\n", i, Value);
            break;
        }
    }
    ok(i == ROUNDS, "%lu rounds\n", i);
    WaitForSingleObject(Thread, 10000);
    CloseHandle(Thread);
    CloseHandle(Out);
    CloseHandle(Ping);
    CloseHandle(Pong);
}

START_TEST(MailslotClose)
{
    TestTimeout();
    TestPingPong();
    TestClose();
    TestRoot();
}
