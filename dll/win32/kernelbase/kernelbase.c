/*
 * PROJECT:     ReactOS KernelBase
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Minimal Win7+/Win8 KernelBase.dll entry points used by Cygwin
 *              and msys2 runtimes that probe KernelBase via LoadLibrary +
 *              GetProcAddress.  Only the entries that those runtimes actually
 *              call (or fatally require be loadable) are provided here.
 */

#define WIN32_NO_STATUS
#define _KERNEL32_
#include <windef.h>
#include <winbase.h>
#include <winerror.h>

#define NTOS_MODE_USER
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/rtlfuncs.h>

NTSYSAPI NTSTATUS WINAPI RtlWow64GetProcessMachines(HANDLE Process,
                                                     USHORT *ProcessMachine,
                                                     USHORT *NativeMachine);

/* Used by wine/locale.c and wine/console.c */
WCHAR system_dir[MAX_PATH];
void init_locale(HMODULE module);

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hinst);
        GetSystemDirectoryW(system_dir, MAX_PATH);
        init_locale(hinst);
    }
    return TRUE;
}

/*
 * @implemented
 *
 * Returns the system interrupt time in 100-ns units.  ReactOS does not yet
 * track suspend time, so the biased and unbiased values are identical;
 * "Precise" means "do not snap to the most recent timer tick".  Both
 * variants read the shared KSYSTEM_TIME atomically. As on Windows, the
 * interrupt time functions return nothing and the unbiased ones a BOOL.
 */
VOID WINAPI QueryInterruptTime(PULONGLONG InterruptTime)
{
    LARGE_INTEGER Time;

    Time = KiReadSystemTime(&SharedUserData->InterruptTime);
    *InterruptTime = (ULONGLONG)Time.QuadPart;
}

VOID WINAPI QueryInterruptTimePrecise(PULONGLONG InterruptTime)
{
    QueryInterruptTime(InterruptTime);
}

BOOL WINAPI QueryUnbiasedInterruptTime(PULONGLONG UnbiasedTime)
{
    if (UnbiasedTime == NULL)
    {
        SetLastError(ERROR_NOACCESS);
        return FALSE;
    }
    QueryInterruptTime(UnbiasedTime);
    return TRUE;
}

BOOL WINAPI QueryUnbiasedInterruptTimePrecise(PULONGLONG UnbiasedTime)
{
    return QueryUnbiasedInterruptTime(UnbiasedTime);
}

/*
 * @unimplemented
 *
 * Real implementation lives in kernel32 starting at WINVER 0xA00; for our
 * NT 6.x targets the symbol is not exported there, so provide a soft stub
 * that satisfies cygwin's GetProcAddress probe and reports the call as
 * unimplemented.  Cygwin tolerates a non-success HRESULT here (the autoload
 * entry has the notimp flag set).
 */
HRESULT WINAPI SetThreadDescription(HANDLE hThread, PCWSTR lpThreadDescription)
{
    (void)hThread;
    (void)lpThreadDescription;
    return E_NOTIMPL;
}

BOOL WINAPI IsWow64Process2(HANDLE Process, USHORT *ProcessMachine,
                            USHORT *NativeMachine)
{
    NTSTATUS Status;

    Status = RtlWow64GetProcessMachines(Process, ProcessMachine, NativeMachine);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }
    return TRUE;
}

/*
 * @implemented
 *
 * The memory manager must apply address limits and alignment while it
 * searches for the free range. A misaligned success breaks callers that
 * use the low bits of the reservation address for pointer compression.
 */
LPVOID WINAPI VirtualAlloc2(HANDLE Process,
                            PVOID BaseAddress,
                            SIZE_T Size,
                            ULONG AllocationType,
                            ULONG PageProtection,
                            PMEM_EXTENDED_PARAMETER ExtendedParameters,
                            ULONG ParameterCount)
{
#if DLL_EXPORT_VERSION >= 0xA00
    NTSTATUS Status;
#endif

    if (Process == NULL)
        Process = GetCurrentProcess();

#if DLL_EXPORT_VERSION >= 0xA00
    Status = NtAllocateVirtualMemoryEx(Process, &BaseAddress, &Size,
                                       AllocationType, PageProtection,
                                       ExtendedParameters, ParameterCount);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return NULL;
    }

    return BaseAddress;
#else
    UNREFERENCED_PARAMETER(ExtendedParameters);
    if (ParameterCount)
    {
        SetLastError(ERROR_NOT_SUPPORTED);
        return NULL;
    }

    return VirtualAllocEx(Process, BaseAddress, Size, AllocationType, PageProtection);
#endif
}

/*
 * @implemented
 *
 * Win8+ address-based wait primitive.  The Windows API takes a millisecond
 * timeout; RtlWaitOnAddress takes a relative LARGE_INTEGER in 100-ns units
 * (negative).  WakeByAddressSingle/All are pure forwarders (see .spec).
 *
 * Only emit this when the build's DLL_EXPORT_VERSION is Win8+: lower
 * targets don't export RtlWaitOnAddress from ntdll, so the link would
 * fail even though the function isn't exported by kernelbase here either.
 */
#if DLL_EXPORT_VERSION >= 0x602
BOOL WINAPI WaitOnAddress(volatile VOID *Address,
                          PVOID CompareAddress,
                          SIZE_T AddressSize,
                          DWORD dwMilliseconds)
{
    NTSTATUS Status;
    LARGE_INTEGER Timeout;
    PLARGE_INTEGER TimeoutPtr = NULL;

    if (dwMilliseconds != INFINITE)
    {
        Timeout.QuadPart = -(LONGLONG)dwMilliseconds * 10000LL;
        TimeoutPtr = &Timeout;
    }

    Status = RtlWaitOnAddress((PVOID)Address, CompareAddress, AddressSize, TimeoutPtr);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }
    return TRUE;
}
#endif /* DLL_EXPORT_VERSION >= 0x602 */
