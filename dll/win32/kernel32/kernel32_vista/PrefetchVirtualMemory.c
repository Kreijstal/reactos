/*
 * PROJECT:     ReactOS Win32 Base API
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Implementation of PrefetchVirtualMemory (Win8+)
 */

#include "k32_vista.h"

#include <ndk/mmfuncs.h>

typedef struct _WIN32_MEMORY_RANGE_ENTRY
{
    PVOID VirtualAddress;
    SIZE_T NumberOfBytes;
} WIN32_MEMORY_RANGE_ENTRY, *PWIN32_MEMORY_RANGE_ENTRY;

C_ASSERT(sizeof(WIN32_MEMORY_RANGE_ENTRY) == sizeof(MEMORY_RANGE_ENTRY));

/*
 * @implemented
 */
BOOL
WINAPI
PrefetchVirtualMemory(
    _In_ HANDLE hProcess,
    _In_ ULONG_PTR NumberOfEntries,
    _In_ PWIN32_MEMORY_RANGE_ENTRY VirtualAddresses,
    _In_ ULONG Flags)
{
#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN10)
    NTSTATUS Status;

    /* Ask the memory manager to bring the ranges in */
    Status = NtSetInformationVirtualMemory(hProcess,
                                           VmPrefetchInformation,
                                           NumberOfEntries,
                                           (PMEMORY_RANGE_ENTRY)VirtualAddresses,
                                           &Flags,
                                           sizeof(Flags));
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }
#else
    /* Builds before Win10 have no NtSetInformationVirtualMemory service;
     * prefetching is only a hint, so there is nothing to do */
    UNREFERENCED_PARAMETER(hProcess);
    UNREFERENCED_PARAMETER(NumberOfEntries);
    UNREFERENCED_PARAMETER(VirtualAddresses);
    UNREFERENCED_PARAMETER(Flags);
#endif
    return TRUE;
}
