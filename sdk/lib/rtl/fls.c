/*
 * PROJECT:     ReactOS runtime library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Implementation of fiber local storage (FLS) functions
 * COPYRIGHT:   Copyright 2026 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

#include <rtl.h>

#define NDEBUG
#include <debug.h>

//
// References:
// - https://devblogs.microsoft.com/oldnewthing/20191011-00?p=102989
// - https://dronesec.net/blog/code-execution-via-fiber-local-storage/
// - https://wine-devel.winehq.narkive.com/63970k7i/implementing-fiber-local-storage-callbacks-sharing-data-between-dlls
// - https://github.com/ElliotKillick/operating-system-design-review/blob/main/code/windows/fls-concurrency/fls-experiment.c
// - https://ntquery.wordpress.com/2014/03/29/anti-debug-fiber-local-storage-fls/
//

#if (DLL_EXPORT_VERSION < _WIN32_WINNT_WIN10)

/* The FLS lock. We don't use it yet since kernel32 uses the PEB lock and we need to synchronize with this for now */
//RTL_SRWLOCK RtlpFlsLock = RTL_SRWLOCK_INIT;

static
VOID
RtlpAcquireFlsLock(VOID)
{
    /* Acquire the lock */
    //RtlAcquireSRWLockExclusive(&RtlpFlsLock);
    RtlAcquirePebLock();
}

static
VOID
RtlpReleaseFlsLock(VOID)
{
    /* Release the lock */
    //RtlReleaseSRWLockExclusive(&RtlpFlsLock);
    RtlReleasePebLock();
}

static
NTSTATUS
RtlpAllocateFlsCallbackArray(VOID)
{
    PPEB peb = NtCurrentPeb();
    PVOID* newCallbacks;

    /* Allocate a new callback array */
    newCallbacks = RtlAllocateHeap(RtlGetProcessHeap(),
                                   HEAP_ZERO_MEMORY,
                                   FLS_CALLBACK_ARRAY_SIZE(RTL_FLS_MAXIMUM_AVAILABLE));
    if (newCallbacks == NULL)
    {
        return STATUS_NO_MEMORY;
    }

    RtlpAcquireFlsLock();

    if (peb->FlsCallback == NULL)
    {
        peb->FlsCallback = newCallbacks;
        newCallbacks = NULL;
    }

    RtlpReleaseFlsLock();

    /* Clean up, if needed */
    if (newCallbacks != NULL)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, newCallbacks);
    }

    return STATUS_SUCCESS;
}

static
NTSTATUS
RtlpAllocateThreadFlsData(VOID)
{
    PTEB teb = NtCurrentTeb();
    PRTL_FLS_DATA newFlsData;

    ASSERT(teb->FlsData == NULL);

    /* Allocate a new thread FLS data structure */
    newFlsData = RtlAllocateHeap(RtlGetProcessHeap(),
                                 HEAP_ZERO_MEMORY,
                                 sizeof(RTL_FLS_DATA));
    if (newFlsData == NULL)
    {
        return STATUS_NO_MEMORY;
    }

    PPEB peb = NtCurrentPeb();

    RtlpAcquireFlsLock();
    InsertTailList(&peb->FlsListHead, &newFlsData->ListEntry);
    RtlpReleaseFlsLock();

    teb->FlsData = newFlsData;

    return STATUS_SUCCESS;
}

// Windows 11
NTSTATUS
NTAPI
RtlFlsAllocEx(
    _In_ PFLS_CALLBACK_FUNCTION Callback,
    _Out_opt_ PULONG Unknown,
    _Out_ PULONG FlsIndex)
{
    PPEB peb = NtCurrentPeb();
    PTEB teb = NtCurrentTeb();
    NTSTATUS status;
    ULONG index;

    /* Check if we have a thread FLS data structure */
    if (teb->FlsData == NULL)
    {
        /* Allocate a new thread FLS data structure */
        status = RtlpAllocateThreadFlsData();
        if (!NT_SUCCESS(status))
        {
            return status;
        }
    }

    /* Check if we need to allocate the callback array */
    if (peb->FlsCallback == NULL)
    {
        status = RtlpAllocateFlsCallbackArray();
        if (!NT_SUCCESS(status))
        {
            return status;
        }
    }

    RtlpAcquireFlsLock();

    /* Find a free index */
    index = RtlFindClearBitsAndSet(peb->FlsBitmap, 1, 0);
    if (index == -1)
    {
        RtlpReleaseFlsLock();
        return STATUS_NO_MEMORY;
    }

    /* Set the callback */
    FLS_SET_CALLBACK(peb, index, Callback);

    /* Update high index */
    peb->FlsHighIndex = max(peb->FlsHighIndex, index);

    RtlpReleaseFlsLock();

    /* Return the index */
    *FlsIndex = index;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlFlsAlloc(
    _In_ PFLS_CALLBACK_FUNCTION Callback,
    _Out_ PULONG FlsIndex)
{
    return RtlFlsAllocEx(Callback, NULL, FlsIndex);
}

NTSTATUS
NTAPI
RtlFlsFree(
    _In_ ULONG FlsIndex)
{
    PPEB peb = NtCurrentPeb();
    PRTL_BITMAP flsBitmap = peb->FlsBitmap;

    /* Check if the FLS index is within the valid range */
    if ((FlsIndex == 0) || (FlsIndex >= FLS_MAXIMUM_AVAILABLE))
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlpAcquireFlsLock();

    /* Validate that the bit is set */
    if (!RtlCheckBit(flsBitmap, FlsIndex))
    {
        RtlpReleaseFlsLock();
        return STATUS_INVALID_PARAMETER;
    }

    /* Check if there is a callback */
    PFLS_CALLBACK_FUNCTION callbackFunction = FLS_GET_CALLBACK(peb, FlsIndex);

    /* Clear the FLS index bit */
    RtlClearBit(peb->FlsBitmap, FlsIndex);

    /* Protect with SEH to guard against a broken callback.
       Note: Vista doesn't do that and will leak the FLS lock!
       Windows 10 protects the lock and still manages to clear the values as well.
       We replicate Windows 10 behavior. */
    _SEH2_VOLATILE PLIST_ENTRY listEntry;
    _SEH2_TRY
    {
        /* Loop all thread FLS data structures */
        for (listEntry = peb->FlsListHead.Flink;
             listEntry != &peb->FlsListHead;
             listEntry = listEntry->Flink)
        {
            /* Get the thread FLS data structure */
            PRTL_FLS_DATA flsData = CONTAINING_RECORD(listEntry, RTL_FLS_DATA, ListEntry);

            /* Check if the value is set (!= NULL) */
            if (flsData->Data[FlsIndex] != NULL)
            {
                if (callbackFunction != NULL)
                {
                    callbackFunction(flsData->Data[FlsIndex]);
                }

                flsData->Data[FlsIndex] = NULL;
            }
        }

        /* Clear the callback */
        FLS_SET_CALLBACK(peb, FlsIndex, NULL);
    }
    _SEH2_FINALLY
    {
        /* Check if we got an exception */
        if (_SEH2_AbnormalTermination())
        {
            /* We need to finish clearing the values */
            for (/* the current entry */;
                 listEntry != &peb->FlsListHead;
                 listEntry = listEntry->Flink)
            {
                /* Get the thread FLS data structure and clear the value */
                PRTL_FLS_DATA flsData = CONTAINING_RECORD(listEntry, RTL_FLS_DATA, ListEntry);
                flsData->Data[FlsIndex] = NULL;
            }

            /* Clear the callback */
            FLS_SET_CALLBACK(peb, FlsIndex, NULL);
        }

        RtlpReleaseFlsLock();
    }
    _SEH2_END;

    return STATUS_SUCCESS;
}

// This function has different signatures between Vista and Windows 10
// See https://debugactiveprocess.medium.com/rtlprocessflsdata-as-anti-debugging-technique-c531174c6dc8
// and https://ntquery.wordpress.com/2014/03/29/anti-debug-fiber-local-storage-fls/#more-18
NTSTATUS
NTAPI
RtlProcessFlsData(
    _In_ PRTL_FLS_DATA FlsData)
{
    UNIMPLEMENTED;
    return STATUS_NOT_IMPLEMENTED;
}

#else // (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN10)

/*
 * Since Windows 10 1903 a process can have 4079 FLS indices. The callbacks
 * and the values of each thread or fiber are in 8 arrays, which are allocated
 * when they are needed. The first one is for 16 indices, and each one after it
 * is twice as large. The fields in the PEB are not used any more.
 *
 * The layout is known from the tests (kernel32_winetest fiber, ntdll_apitest
 * RtlFls).
 */
#define RTLP_FLS_ARRAY_COUNT 8
#define RTLP_FLS_FIRST_ARRAY_SIZE 16
#define RTLP_FLS_INDEX_COUNT (RTLP_FLS_FIRST_ARRAY_SIZE * ((1 << RTLP_FLS_ARRAY_COUNT) - 1))

/* The callback of an index that was allocated without one */
#define RTLP_FLS_NO_CALLBACK ((PFLS_CALLBACK_FUNCTION)~(ULONG_PTR)0)

typedef struct _RTLP_FLS_CALLBACK_ENTRY
{
    PVOID Unknown;
    PFLS_CALLBACK_FUNCTION Callback; // NULL when the index is free
} RTLP_FLS_CALLBACK_ENTRY, *PRTLP_FLS_CALLBACK_ENTRY;

typedef struct _RTLP_FLS_CALLBACK_ARRAY
{
    ULONG_PTR Count; // Allocated indices
    RTLP_FLS_CALLBACK_ENTRY Entries[ANYSIZE_ARRAY];
} RTLP_FLS_CALLBACK_ARRAY, *PRTLP_FLS_CALLBACK_ARRAY;

typedef struct _RTLP_FLS_CONTEXT
{
    PRTLP_FLS_CALLBACK_ARRAY CallbackArrays[RTLP_FLS_ARRAY_COUNT];
    LIST_ENTRY ListHead;
    ULONG HighIndex;
} RTLP_FLS_CONTEXT;

typedef struct _RTLP_FLS_DATA
{
    LIST_ENTRY ListEntry;
    PVOID* ValueArrays[RTLP_FLS_ARRAY_COUNT]; // The first element is not used
} RTLP_FLS_DATA, *PRTLP_FLS_DATA;

static RTLP_FLS_CONTEXT RtlpFlsContext =
{
    { NULL },
    { &RtlpFlsContext.ListHead, &RtlpFlsContext.ListHead },
    0
};

/* A callback may use the FLS functions while FlsFree has the lock */
static RTL_CRITICAL_SECTION_DEBUG RtlpFlsLockDebug;
static RTL_CRITICAL_SECTION RtlpFlsLock = { &RtlpFlsLockDebug, -1, 0, 0, 0, 0 };

static
ULONG
RtlpGetFlsArraySize(
    _In_ ULONG ArrayIndex)
{
    return RTLP_FLS_FIRST_ARRAY_SIZE << ArrayIndex;
}

/* Returns the number of the array an index is in, and its position there */
static
ULONG
RtlpGetFlsArrayIndex(
    _In_ ULONG FlsIndex,
    _Out_ PULONG Position)
{
    ULONG arrayIndex = 0;

    ASSERT(FlsIndex < RTLP_FLS_INDEX_COUNT);

    while (FlsIndex >= RtlpGetFlsArraySize(arrayIndex))
    {
        FlsIndex -= RtlpGetFlsArraySize(arrayIndex);
        arrayIndex++;
    }

    *Position = FlsIndex;
    return arrayIndex;
}

/* Gives the current thread its FLS data */
NTSTATUS
NTAPI
RtlpAllocateThreadFlsData(VOID)
{
    PRTLP_FLS_DATA flsData;

    flsData = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*flsData));
    if (flsData == NULL)
    {
        return STATUS_NO_MEMORY;
    }

    RtlEnterCriticalSection(&RtlpFlsLock);
    InsertTailList(&RtlpFlsContext.ListHead, &flsData->ListEntry);
    RtlLeaveCriticalSection(&RtlpFlsLock);

    NtCurrentTeb()->FlsData = flsData;

    return STATUS_SUCCESS;
}

/* Makes sure that the current thread has an array of values */
static
NTSTATUS
RtlpAllocateFlsValueArray(
    _In_ ULONG ArrayIndex)
{
    PRTLP_FLS_DATA flsData;
    NTSTATUS status;

    if (NtCurrentTeb()->FlsData == NULL)
    {
        status = RtlpAllocateThreadFlsData();
        if (!NT_SUCCESS(status))
        {
            return status;
        }
    }

    flsData = NtCurrentTeb()->FlsData;
    if (flsData->ValueArrays[ArrayIndex] == NULL)
    {
        flsData->ValueArrays[ArrayIndex] = RtlAllocateHeap(RtlGetProcessHeap(),
                                                           HEAP_ZERO_MEMORY,
                                                           (RtlpGetFlsArraySize(ArrayIndex) + 1) * sizeof(PVOID));
        if (flsData->ValueArrays[ArrayIndex] == NULL)
        {
            return STATUS_NO_MEMORY;
        }
    }

    return STATUS_SUCCESS;
}

// Windows 11
NTSTATUS
NTAPI
RtlFlsAllocEx(
    _In_ PFLS_CALLBACK_FUNCTION Callback,
    _Out_opt_ PULONG Unknown,
    _Out_ PULONG FlsIndex)
{
    PRTLP_FLS_CALLBACK_ARRAY callbacks = NULL;
    ULONG arrayIndex, arraySize, position, firstIndex = 0;
    NTSTATUS status;

    RtlEnterCriticalSection(&RtlpFlsLock);

    /* Find the first array with a free index */
    for (arrayIndex = 0; arrayIndex < RTLP_FLS_ARRAY_COUNT; arrayIndex++)
    {
        arraySize = RtlpGetFlsArraySize(arrayIndex);
        callbacks = RtlpFlsContext.CallbackArrays[arrayIndex];
        if ((callbacks == NULL) || (callbacks->Count < arraySize))
        {
            break;
        }

        firstIndex += arraySize;
    }

    if (arrayIndex == RTLP_FLS_ARRAY_COUNT)
    {
        RtlLeaveCriticalSection(&RtlpFlsLock);
        return STATUS_NO_MEMORY;
    }

    /* The thread gets the memory for the value now, not when it sets it */
    status = RtlpAllocateFlsValueArray(arrayIndex);
    if (!NT_SUCCESS(status))
    {
        RtlLeaveCriticalSection(&RtlpFlsLock);
        return status;
    }

    if (callbacks == NULL)
    {
        callbacks = RtlAllocateHeap(RtlGetProcessHeap(),
                                    HEAP_ZERO_MEMORY,
                                    FIELD_OFFSET(RTLP_FLS_CALLBACK_ARRAY, Entries) +
                                        arraySize * sizeof(RTLP_FLS_CALLBACK_ENTRY));
        if (callbacks == NULL)
        {
            RtlLeaveCriticalSection(&RtlpFlsLock);
            return STATUS_NO_MEMORY;
        }

        /* Index 0 is never given out */
        if (arrayIndex == 0)
        {
            callbacks->Entries[0].Callback = RTLP_FLS_NO_CALLBACK;
            callbacks->Count = 1;
        }

        RtlpFlsContext.CallbackArrays[arrayIndex] = callbacks;
    }

    /* Windows does not simply take the first free index. It behaves as if it
       began to look at the number of allocated ones. */
    position = (ULONG)callbacks->Count;
    while (callbacks->Entries[position].Callback != NULL)
    {
        position = (position + 1) % arraySize;
    }

    callbacks->Entries[position].Callback = (Callback != NULL) ? Callback : RTLP_FLS_NO_CALLBACK;
    callbacks->Count++;

    /* Update high index */
    RtlpFlsContext.HighIndex = max(RtlpFlsContext.HighIndex, firstIndex + position);

    RtlLeaveCriticalSection(&RtlpFlsLock);

    /* Return the index */
    *FlsIndex = firstIndex + position;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlFlsAlloc(
    _In_ PFLS_CALLBACK_FUNCTION Callback,
    _Out_ PULONG FlsIndex)
{
    return RtlFlsAllocEx(Callback, NULL, FlsIndex);
}

NTSTATUS
NTAPI
RtlFlsFree(
    _In_ ULONG FlsIndex)
{
    PRTLP_FLS_CALLBACK_ARRAY callbacks;
    PFLS_CALLBACK_FUNCTION callback;
    ULONG arrayIndex, position;

    /* Check if the FLS index is within the valid range */
    if ((FlsIndex == 0) || (FlsIndex >= RTLP_FLS_INDEX_COUNT))
    {
        return STATUS_INVALID_PARAMETER;
    }

    arrayIndex = RtlpGetFlsArrayIndex(FlsIndex, &position);

    RtlEnterCriticalSection(&RtlpFlsLock);

    /* Validate that the index is allocated */
    callbacks = RtlpFlsContext.CallbackArrays[arrayIndex];
    callback = (callbacks != NULL) ? callbacks->Entries[position].Callback : NULL;
    if (callback == NULL)
    {
        RtlLeaveCriticalSection(&RtlpFlsLock);
        return STATUS_INVALID_PARAMETER;
    }

    /* The newest thread comes first. A callback that throws must not leave the
       lock behind, and the values are cleared nevertheless. */
    _SEH2_VOLATILE PLIST_ENTRY listEntry = RtlpFlsContext.ListHead.Blink;
    _SEH2_TRY
    {
        while (listEntry != &RtlpFlsContext.ListHead)
        {
            PRTLP_FLS_DATA flsData = CONTAINING_RECORD(listEntry, RTLP_FLS_DATA, ListEntry);
            PVOID* values = flsData->ValueArrays[arrayIndex];

            if ((values != NULL) && (values[position + 1] != NULL))
            {
                PVOID value = values[position + 1];

                /* The value is gone already when the callback is called */
                values[position + 1] = NULL;
                if (callback != RTLP_FLS_NO_CALLBACK)
                {
                    callback(value);
                }
            }

            listEntry = listEntry->Blink;
        }
    }
    _SEH2_FINALLY
    {
        /* Clear what is left after an exception */
        while (listEntry != &RtlpFlsContext.ListHead)
        {
            PRTLP_FLS_DATA flsData = CONTAINING_RECORD(listEntry, RTLP_FLS_DATA, ListEntry);

            if (flsData->ValueArrays[arrayIndex] != NULL)
            {
                flsData->ValueArrays[arrayIndex][position + 1] = NULL;
            }

            listEntry = listEntry->Blink;
        }

        /* Free the index, if the callback did not do that itself */
        if (callbacks->Entries[position].Callback != NULL)
        {
            callbacks->Entries[position].Callback = NULL;
            callbacks->Count--;
        }

        RtlLeaveCriticalSection(&RtlpFlsLock);
    }
    _SEH2_END;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
RtlFlsGetValue(
    _In_ ULONG FlsIndex,
    _Out_ PVOID* FlsData)
{
    PRTLP_FLS_DATA flsData = NtCurrentTeb()->FlsData;
    ULONG arrayIndex, position;

    /* Check if the FLS index is within the valid range */
    if ((FlsIndex == 0) || (FlsIndex >= RTLP_FLS_INDEX_COUNT) || (flsData == NULL))
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Return the value (the function doesn't check if the index is allocated!) */
    arrayIndex = RtlpGetFlsArrayIndex(FlsIndex, &position);
    *FlsData = (flsData->ValueArrays[arrayIndex] != NULL) ?
        flsData->ValueArrays[arrayIndex][position + 1] : NULL;

    return STATUS_SUCCESS;
}

// Windows 11
PVOID
WINAPI
RtlFlsGetValue2(
    _In_ ULONG FlsIndex)
{
    PVOID flsData;

    if (!NT_SUCCESS(RtlFlsGetValue(FlsIndex, &flsData)))
    {
        return NULL;
    }

    return flsData;
}

NTSTATUS
NTAPI
RtlFlsSetValue(
    _In_ ULONG FlsIndex,
    _In_ PVOID FlsData)
{
    PRTLP_FLS_DATA flsData;
    ULONG arrayIndex, position;
    NTSTATUS status;

    /* Check if the FLS index is within the valid range */
    if ((FlsIndex == 0) || (FlsIndex >= RTLP_FLS_INDEX_COUNT))
    {
        return STATUS_INVALID_PARAMETER;
    }

    arrayIndex = RtlpGetFlsArrayIndex(FlsIndex, &position);
    status = RtlpAllocateFlsValueArray(arrayIndex);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    /* Set the value (the function doesn't check if the index is allocated!) */
    flsData = NtCurrentTeb()->FlsData;
    flsData->ValueArrays[arrayIndex][position + 1] = FlsData;

    return STATUS_SUCCESS;
}

// This function has different signatures between Vista and Windows 10
VOID
NTAPI
RtlProcessFlsData(
    _In_ PVOID FlsData,
    _In_ ULONG Flags)
{
    PRTLP_FLS_DATA flsData = FlsData;
    PRTLP_FLS_CALLBACK_ARRAY callbacks;
    PFLS_CALLBACK_FUNCTION callback;
    PLIST_ENTRY listEntry;
    ULONG i, position;
    PVOID value;

    if (flsData == NULL)
    {
        return;
    }

    if (Flags & RTLP_FLS_DATA_RUN_CALLBACKS)
    {
        /* Take it off the list, so RtlFlsFree no longer visits it. It can be
           off already: a callback can end the process. */
        RtlEnterCriticalSection(&RtlpFlsLock);
        for (listEntry = RtlpFlsContext.ListHead.Flink;
             listEntry != &RtlpFlsContext.ListHead;
             listEntry = listEntry->Flink)
        {
            if (listEntry == &flsData->ListEntry)
            {
                RemoveEntryList(listEntry);
                break;
            }
        }
        RtlLeaveCriticalSection(&RtlpFlsLock);

        /* Clear the values. Don't hold the lock for the callbacks: they can
           wait for a thread that needs it. */
        for (i = 0; i < RTLP_FLS_ARRAY_COUNT; i++)
        {
            if (flsData->ValueArrays[i] == NULL)
            {
                continue;
            }

            for (position = 0; position < RtlpGetFlsArraySize(i); position++)
            {
                value = flsData->ValueArrays[i][position + 1];
                if (value == NULL)
                {
                    continue;
                }

                RtlEnterCriticalSection(&RtlpFlsLock);
                callbacks = RtlpFlsContext.CallbackArrays[i];
                callback = (callbacks != NULL) ? callbacks->Entries[position].Callback : NULL;
                RtlLeaveCriticalSection(&RtlpFlsLock);

                flsData->ValueArrays[i][position + 1] = NULL;
                if ((callback != NULL) && (callback != RTLP_FLS_NO_CALLBACK))
                {
                    callback(value);
                }
            }
        }
    }

    if (Flags & RTLP_FLS_DATA_FREE)
    {
        for (i = 0; i < RTLP_FLS_ARRAY_COUNT; i++)
        {
            if (flsData->ValueArrays[i] != NULL)
            {
                RtlFreeHeap(RtlGetProcessHeap(), 0, flsData->ValueArrays[i]);
            }
        }

        RtlFreeHeap(RtlGetProcessHeap(), 0, flsData);
    }
}

#endif // (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN10)
