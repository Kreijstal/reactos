/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

NTSYSAPI PVOID NTAPI RtlFindExportedRoutineByName(PVOID Module, PCSTR Name);
PVOID Wow64FexGuestNtdll(VOID);
NTSTATUS Wow64FexProcessInit(VOID);
NTSTATUS Wow64FexThreadInit(PCONTEXT Context);

typedef struct
{
    VOID (WINAPI *ProcessInit)(VOID);
    VOID (WINAPI *ThreadInit)(VOID);
    VOID (WINAPI *Simulate)(VOID);
    PVOID (WINAPI *GetBopCode)(VOID);
    NTSTATUS (WINAPI *GetContext)(HANDLE, HANDLE, PVOID, PWOW64_CONTEXT);
    NTSTATUS (WINAPI *SetContext)(HANDLE, HANDLE, PVOID, PWOW64_CONTEXT);
    NTSTATUS (WINAPI *SuspendLocalThread)(HANDLE, PULONG);
    NTSTATUS (WINAPI *ResetToConsistentState)(PEXCEPTION_POINTERS);
    VOID (WINAPI *FlushInstructionCache2)(const VOID *, SIZE_T);
    VOID (WINAPI *NotifyMemoryAlloc)(PVOID, SIZE_T, ULONG, ULONG, BOOL, NTSTATUS);
    VOID (WINAPI *NotifyMemoryProtect)(PVOID, SIZE_T, ULONG, BOOL, NTSTATUS);
    VOID (WINAPI *NotifyMemoryFree)(PVOID, SIZE_T, ULONG, BOOL, NTSTATUS);
    VOID (WINAPI *NotifyMemoryDirty)(PVOID, SIZE_T);
    VOID (WINAPI *NotifyUnmapViewOfSection)(PVOID, BOOL, NTSTATUS);
    NTSTATUS (WINAPI *NotifyMapViewOfSection)(PVOID, PVOID, PVOID, SIZE_T, ULONG, ULONG);
    VOID (WINAPI *NotifyReadFile)(HANDLE, PVOID, SIZE_T, BOOL, NTSTATUS);
    VOID (WINAPI *ThreadTerm)(HANDLE, LONG);
    VOID (WINAPI *ProcessTerm)(HANDLE, BOOL, NTSTATUS);
} WOW64_FEX_BACKEND;

extern WOW64_FEX_BACKEND Fex;
