/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System calls that get arguments no caller should pass must fail, and nothing else
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

typedef NTSTATUS (NTAPI *FN_NtAlpcAcceptConnectPort)(PHANDLE, HANDLE, ULONG, POBJECT_ATTRIBUTES, PVOID,
                                                     PVOID, PVOID, PVOID, BOOLEAN);
typedef NTSTATUS (NTAPI *FN_NtSetEventBoostPriority)(HANDLE);

#define BAD_POINTER ((PVOID)(ULONG_PTR)0x10)
#ifdef _WIN64
#define KERNEL_POINTER ((PVOID)0xFFFFF80000000000ULL)
#else
#define KERNEL_POINTER ((PVOID)0xFFFFF000UL)
#endif

static
VOID
TestAlpcAccept(VOID)
{
    FN_NtAlpcAcceptConnectPort pNtAlpcAcceptConnectPort;
    PORT_MESSAGE Message;
    HANDLE Port = NULL;
    NTSTATUS Status;

    pNtAlpcAcceptConnectPort = (FN_NtAlpcAcceptConnectPort)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                          "NtAlpcAcceptConnectPort");
    if (!pNtAlpcAcceptConnectPort)
    {
        skip("NtAlpcAcceptConnectPort is not available\n");
        return;
    }

    RtlZeroMemory(&Message, sizeof(Message));
    Status = pNtAlpcAcceptConnectPort(&Port, NULL, 0, NULL, BAD_POINTER, NULL, &Message, NULL, TRUE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
    Status = pNtAlpcAcceptConnectPort(&Port, NULL, 0, NULL, BAD_POINTER, NULL, &Message, NULL, FALSE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
    Status = pNtAlpcAcceptConnectPort(&Port, NULL, 0, NULL, NULL, NULL, BAD_POINTER, NULL, FALSE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
}

static
VOID
TestEventBoost(VOID)
{
    FN_NtSetEventBoostPriority pNtSetEventBoostPriority;
    HANDLE Event;
    NTSTATUS Status;

    pNtSetEventBoostPriority = (FN_NtSetEventBoostPriority)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                                                          "NtSetEventBoostPriority");
    if (!pNtSetEventBoostPriority)
    {
        skip("NtSetEventBoostPriority is not available\n");
        return;
    }

    Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    Status = pNtSetEventBoostPriority(Event);
    ok_ntstatus(Status, STATUS_SUCCESS);
    ok_long(WaitForSingleObject(Event, 0), WAIT_OBJECT_0);
    CloseHandle(Event);

    /* Only a synchronization event has one thread to boost */
    Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    Status = pNtSetEventBoostPriority(Event);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
    ok_long(WaitForSingleObject(Event, 0), WAIT_TIMEOUT);
    CloseHandle(Event);
}

/* A handle has to stay usable after a call that it was not made for */
static
VOID
TestWriteToEvent(VOID)
{
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset;
    CHAR Data[] = "Data";
    HANDLE Event;
    NTSTATUS Status;
    ULONG i;

    Offset.QuadPart = 0;
    Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < 2; i++)
    {
        Status = NtWriteFile(Event, NULL, NULL, NULL, &IoStatus, Data, sizeof(Data), &Offset, NULL);
        ok_ntstatus(Status, STATUS_OBJECT_TYPE_MISMATCH);
    }
    ok(SetEvent(Event), "SetEvent failed: %lu\n", GetLastError());
    ok(CloseHandle(Event), "CloseHandle failed: %lu\n", GetLastError());
}

/* The security quality of service is a second pointer to check */
static
VOID
TestCreateToken(VOID)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    TOKEN_PRIMARY_GROUP PrimaryGroup = { NULL };
    TOKEN_PRIVILEGES Privileges = { 0 };
    TOKEN_GROUPS Groups = { 0 };
    TOKEN_SOURCE Source = { "Test" };
    TOKEN_USER User = { { NULL } };
    LARGE_INTEGER ExpirationTime = { { 0 } };
    LUID AuthenticationId = { 0 };
    HANDLE Token = NULL;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    ObjectAttributes.SecurityQualityOfService = KERNEL_POINTER;
    Status = NtCreateToken(&Token, TOKEN_ALL_ACCESS, &ObjectAttributes, TokenPrimary, &AuthenticationId,
                           &ExpirationTime, &User, &Groups, &Privileges, NULL, &PrimaryGroup, NULL, &Source);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
}

static
VOID
TestInitializeDevice(VOID)
{
    PLUGPLAY_CONTROL_DEVICE_CONTROL_DATA Data;
    NTSTATUS Status;

    RtlZeroMemory(&Data, sizeof(Data));
    Status = NtPlugPlayControl(PlugPlayControlInitializeDevice, &Data, sizeof(Data));
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
}

#ifdef _M_AMD64
static
VOID
TestContexts(VOID)
{
    static CONTEXT Context;
    EXCEPTION_RECORD Record;
    LDT_ENTRY Entry;
    INITIAL_TEB InitialTeb;
    CLIENT_ID ClientId;
    HANDLE Thread = NULL;
    NTSTATUS Status;

    /* No flags at all, and those of an x86 context */
    RtlZeroMemory(&Context, sizeof(Context));
    Status = NtContinue(&Context, FALSE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
    Context.ContextFlags = 0x10007;
    Status = NtContinue(&Context, FALSE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);

    Status = NtSetContextThread(NtCurrentThread(), &Context);
    ok_ntstatus(Status, STATUS_INVALID_PARAMETER);
    Status = NtGetContextThread(NtCurrentThread(), &Context);
    ok_ntstatus(Status, STATUS_INVALID_PARAMETER);

    /* A new thread needs its control registers */
    RtlZeroMemory(&InitialTeb, sizeof(InitialTeb));
    Status = NtCreateThread(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), &ClientId, &Context,
                            &InitialTeb, TRUE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);

    RtlZeroMemory(&Record, sizeof(Record));
    Record.ExceptionCode = 0xE0001234;
    Status = NtRaiseException(&Record, &Context, TRUE);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);

    RtlZeroMemory(&Entry, sizeof(Entry));
    Status = NtSetLdtEntries(0, Entry, 0, Entry);
    ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
}
#endif

START_TEST(BadArguments)
{
    TestAlpcAccept();
    TestEventBoost();
    TestWriteToEvent();
    TestCreateToken();
    TestInitializeDevice();
#ifdef _M_AMD64
    TestContexts();
#endif
}
