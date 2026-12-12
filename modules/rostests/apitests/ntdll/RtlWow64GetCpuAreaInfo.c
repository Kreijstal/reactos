/*
 * PROJECT: ReactOS API tests
 * LICENSE: GPL-2.0-or-later
 * PURPOSE: Validate the i386 context ABI consumed by the FEX WoW64 front end
 */
#include "precomp.h"

START_TEST(RtlWow64GetCpuAreaInfo)
{
    struct
    {
        USHORT Flags, Machine;
        WOW64_CONTEXT Context;
        PVOID ContextEx;
    } Cpu = {0};
    struct
    {
        PVOID Context, ContextEx, Flags, ReservedCpu;
        ULONG ContextMask;
        USHORT Machine, Reserved;
        ULONG64 Unknown;
    } Info;
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    NTSTATUS (NTAPI *GetArea)(PVOID, ULONG, PVOID);
    PVOID (NTAPI *FindRoutine)(PVOID, PCSTR);
    NTSTATUS Status;
    NTSTATUS (NTAPI *GetFullName)(PVOID, PUNICODE_STRING);
    int *(__cdecl *GetErrno)(void);
    double (__cdecl *Atan2)(double, double);
    UNICODE_STRING Name;
    WCHAR Buffer[MAX_PATH];

    GetFullName = (PVOID)GetProcAddress(Ntdll, "LdrGetDllFullName");
    GetErrno = (PVOID)GetProcAddress(Ntdll, "_errno");
    Atan2 = (PVOID)GetProcAddress(Ntdll, "atan2");
    ok(GetFullName && GetErrno && Atan2, "missing FEX dependencies\n");
    if (GetFullName)
    {
        Name.Buffer = Buffer;
        Name.MaximumLength = sizeof(WCHAR);
        Name.Length = 0;
        ok(GetFullName(NULL, &Name) == STATUS_BUFFER_TOO_SMALL, "accepted short path buffer\n");
        Name.MaximumLength = sizeof(Buffer);
        Status = GetFullName(Ntdll, &Name);
        ok(Status == STATUS_SUCCESS && Name.Length && !Buffer[Name.Length / sizeof(WCHAR)],
           "unexpected name result %lx, length %u\n", Status, Name.Length);
        ok(GetFullName((PVOID)1, &Name) == STATUS_DLL_NOT_FOUND, "accepted unknown module\n");
    }
    if (GetErrno)
        ok(GetErrno() == (int *)&NtCurrentTeb()->TlsSlots[16], "wrong errno address\n");
    if (Atan2)
        ok(Atan2(0.0, 1.0) == 0.0 && Atan2(1.0, 0.0) > 1.5, "unexpected atan2 result\n");

    GetArea = (PVOID)GetProcAddress(Ntdll, "RtlWow64GetCpuAreaInfo");
    FindRoutine = (PVOID)GetProcAddress(Ntdll, "RtlFindExportedRoutineByName");
    ok(GetArea && FindRoutine, "Missing guest loader exports\n");
    if (!GetArea || !FindRoutine)
        return;

    ok(FindRoutine(Ntdll, "RtlWow64GetCpuAreaInfo") == (PVOID)GetArea, "wrong function address\n");
    ok(!FindRoutine(Ntdll, "NotAnNtdllExport"), "unexpected export\n");
    ok(GetArea(&Cpu, 0, &Info) == STATUS_INVALID_PARAMETER, "accepted unknown CPU\n");
    Cpu.Machine = IMAGE_FILE_MACHINE_I386;
    memset(&Info, 0xcc, sizeof(Info));
    Status = GetArea(&Cpu, 0, &Info);
    ok(Status == STATUS_SUCCESS, "GetArea returned %lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;
    ok(Info.Context == &Cpu.Context, "wrong context offset\n");
    ok(Info.ContextEx == &Cpu.ContextEx, "wrong extension offset\n");
    ok(Info.Flags == &Cpu.Context.ContextFlags, "incorrect flags location\n");
    ok(Info.ReservedCpu == &Cpu, "incorrect CPU area\n");
    ok(Info.ContextMask == WOW64_CONTEXT_i386, "wrong mask %lx\n", Info.ContextMask);
    ok(Info.Machine == IMAGE_FILE_MACHINE_I386, "wrong machine %x\n", Info.Machine);
    ok(!Info.Reserved && !Info.Unknown, "reserved bytes were not cleared\n");
}
