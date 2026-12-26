/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for CreateRemoteThreadEx
 * COPYRIGHT:   Copyright 2026 Rainb <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <ndk/psfuncs.h>

/* Not in the headers for all versions */
#define ATTRIBUTE_PARENT_PROCESS    0x00020000
#define ATTRIBUTE_GROUP_AFFINITY    0x00030003
#define ATTRIBUTE_IDEAL_PROCESSOR   0x00030005

typedef HANDLE (WINAPI *FN_CREATE)(HANDLE, LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, PVOID, LPDWORD);
typedef BOOL (WINAPI *FN_INIT)(PVOID, DWORD, DWORD, PSIZE_T);
typedef BOOL (WINAPI *FN_UPDATE)(PVOID, DWORD, DWORD_PTR, PVOID, SIZE_T, PVOID, PSIZE_T);
typedef BOOL (WINAPI *FN_IDEAL)(HANDLE, PPROCESSOR_NUMBER);

static FN_CREATE pCreateRemoteThreadEx;
static FN_INIT pInitializeProcThreadAttributeList;
static FN_UPDATE pUpdateProcThreadAttribute;
static FN_IDEAL pGetThreadIdealProcessorEx;

static DWORD_PTR ThreadAffinity;

static
DWORD
WINAPI
ThreadProc(
    _In_ PVOID Parameter)
{
    THREAD_BASIC_INFORMATION Info;

    if (NT_SUCCESS(NtQueryInformationThread(NtCurrentThread(), ThreadBasicInformation, &Info, sizeof(Info), NULL)))
        ThreadAffinity = Info.AffinityMask;
    return PtrToUlong(Parameter) + GetCurrentThreadId();
}

static
BOOL
RunThread(
    _In_opt_ PVOID List)
{
    HANDLE Thread;
    DWORD ThreadId = 0, ExitCode = 0;

    ThreadAffinity = 0;
    SetLastError(0xdeadbeef);
    Thread = pCreateRemoteThreadEx(GetCurrentProcess(), NULL, 0, ThreadProc, UlongToPtr(1000), 0, List, &ThreadId);
    if (!Thread)
        return FALSE;
    ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread does not end\n");
    ok(GetExitCodeThread(Thread, &ExitCode), "GetExitCodeThread failed: %lu\n", GetLastError());
    ok(ExitCode == ThreadId + 1000, "Exit code %lu, thread ID %lu\n", ExitCode, ThreadId);
    CloseHandle(Thread);
    return TRUE;
}

/* The name goes through the same call as the attributes */
static
VOID
TestThreadName(VOID)
{
    HRESULT (WINAPI *pSetThreadDescription)(HANDLE, PCWSTR);
    HRESULT (WINAPI *pGetThreadDescription)(HANDLE, PWSTR*);
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    PWSTR Name = NULL;
    HRESULT hr;

    pSetThreadDescription = (PVOID)GetProcAddress(Kernel32, "SetThreadDescription");
    pGetThreadDescription = (PVOID)GetProcAddress(Kernel32, "GetThreadDescription");
    if (!pSetThreadDescription || !pGetThreadDescription)
    {
        skip("No thread descriptions\n");
        return;
    }

    hr = pSetThreadDescription(GetCurrentThread(), L"worker 1");
    ok(SUCCEEDED(hr), "SetThreadDescription failed: 0x%lx\n", hr);
    hr = pGetThreadDescription(GetCurrentThread(), &Name);
    ok(SUCCEEDED(hr), "GetThreadDescription failed: 0x%lx\n", hr);
    ok(Name && !wcscmp(Name, L"worker 1"), "Wrong name %S\n", Name ? Name : L"(null)");
    LocalFree(Name);
}

START_TEST(CreateRemoteThreadEx)
{
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    ULONG_PTR Buffer[32];
    DWORD_PTR ProcessMask, SystemMask, Mask;
    PROCESSOR_NUMBER Ideal, Actual;
    GROUP_AFFINITY Affinity;
    HANDLE Thread, Process;
    UCHAR Last = 0;
    SIZE_T Size;

    pCreateRemoteThreadEx = (FN_CREATE)GetProcAddress(Kernel32, "CreateRemoteThreadEx");
    pInitializeProcThreadAttributeList = (FN_INIT)GetProcAddress(Kernel32, "InitializeProcThreadAttributeList");
    pUpdateProcThreadAttribute = (FN_UPDATE)GetProcAddress(Kernel32, "UpdateProcThreadAttribute");
    pGetThreadIdealProcessorEx = (FN_IDEAL)GetProcAddress(Kernel32, "GetThreadIdealProcessorEx");
    if (!pCreateRemoteThreadEx)
    {
#if (DLL_EXPORT_VERSION >= 0x601)
        ok(FALSE, "CreateRemoteThreadEx is missing\n");
#else
        ok(GetNTVersion() < _WIN32_WINNT_WIN7, "CreateRemoteThreadEx is missing\n");
#endif
        return;
    }

    TestThreadName();

    ok(RunThread(NULL), "Without a list: error %lu\n", GetLastError());

    GetProcessAffinityMask(GetCurrentProcess(), &ProcessMask, &SystemMask);
    for (Mask = ProcessMask; Mask >>= 1; )
        Last++;
    Mask = (DWORD_PTR)1 << Last;

    /* The affinity is there before the thread runs */
    Size = sizeof(Buffer);
    ok(pInitializeProcThreadAttributeList(Buffer, 2, 0, &Size), "Error %lu, size %Iu\n", GetLastError(), Size);
    ok(RunThread(Buffer), "Empty list: error %lu\n", GetLastError());
    ZeroMemory(&Affinity, sizeof(Affinity));
    Affinity.Mask = Mask;
    SetLastError(0xdeadbeef);
    ok(!pUpdateProcThreadAttribute(Buffer, 0, ATTRIBUTE_GROUP_AFFINITY, &Affinity, sizeof(Affinity) - 1, NULL, NULL), "Wrong size accepted\n");
    ok(GetLastError() == ERROR_BAD_LENGTH, "Error %lu\n", GetLastError());
    ok(pUpdateProcThreadAttribute(Buffer, 0, ATTRIBUTE_GROUP_AFFINITY, &Affinity, sizeof(Affinity), NULL, NULL), "Error %lu\n", GetLastError());
    ok(RunThread(Buffer), "Affinity: error %lu\n", GetLastError());
    ok(ThreadAffinity == Mask, "Affinity 0x%Ix, expected 0x%Ix\n", ThreadAffinity, Mask);

    /* The same with an ideal processor */
    ZeroMemory(&Ideal, sizeof(Ideal));
    Ideal.Number = Last;
    ok(pUpdateProcThreadAttribute(Buffer, 0, ATTRIBUTE_IDEAL_PROCESSOR, &Ideal, sizeof(Ideal), NULL, NULL), "Error %lu\n", GetLastError());
    Thread = pCreateRemoteThreadEx(GetCurrentProcess(), NULL, 0, ThreadProc, NULL, CREATE_SUSPENDED, Buffer, NULL);
    ok(Thread != NULL, "Ideal processor: error %lu\n", GetLastError());
    if (Thread)
    {
        FillMemory(&Actual, sizeof(Actual), 0xFF);
        ok(pGetThreadIdealProcessorEx(Thread, &Actual), "Error %lu\n", GetLastError());
        ok(Actual.Group == 0 && Actual.Number == Last, "Processor %u:%u, expected 0:%u\n", Actual.Group, Actual.Number, Last);
        ok(Ideal.Number == Last, "The value of the caller was changed to %u\n", Ideal.Number);
        ok(ResumeThread(Thread) == 1, "The thread was not suspended\n");
        ok(WaitForSingleObject(Thread, 10000) == WAIT_OBJECT_0, "The thread does not end\n");
        CloseHandle(Thread);
    }

    /* A processor that does not exist */
    Affinity.Mask = 0;
    ok(!RunThread(Buffer), "An empty mask was accepted\n");
    ok(GetLastError() == ERROR_INVALID_PARAMETER, "Error %lu\n", GetLastError());

    /* An attribute for processes */
    Size = sizeof(Buffer);
    ok(pInitializeProcThreadAttributeList(Buffer, 1, 0, &Size), "Error %lu\n", GetLastError());
    Process = GetCurrentProcess();
    ok(pUpdateProcThreadAttribute(Buffer, 0, ATTRIBUTE_PARENT_PROCESS, &Process, sizeof(Process), NULL, NULL), "Error %lu\n", GetLastError());
    ok(!RunThread(Buffer), "A process attribute was accepted\n");
    ok(GetLastError() == ERROR_INVALID_PARAMETER, "Error %lu\n", GetLastError());
}
