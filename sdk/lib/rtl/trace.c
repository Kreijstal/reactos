/*
 * PROJECT:         ReactOS Run-Time Library
 * LICENSE:         BSD - See COPYING.ARM in the top level directory
 * PURPOSE:         Rtl Trace Routines
 */

/* INCLUDES *******************************************************************/

#include <rtl.h>
#define NDEBUG
#include <debug.h>

static RTL_UNLOAD_EVENT_TRACE RtlpUnloadEventTrace[RTL_UNLOAD_EVENT_TRACE_NUMBER];
static UINT RtlpUnloadEventTraceIndex = 0;

/* What RtlGetUnloadEventTraceEx points to: debuggers and crash reporters
   read them at the same addresses in other processes */
static ULONG RtlpUnloadEventTraceSize = sizeof(RTL_UNLOAD_EVENT_TRACE);
static ULONG RtlpUnloadEventTraceCount = RTL_UNLOAD_EVENT_TRACE_NUMBER;
static PRTL_UNLOAD_EVENT_TRACE RtlpUnloadEventTraceArray = RtlpUnloadEventTrace;

/* FUNCTIONS ******************************************************************/

PRTL_UNLOAD_EVENT_TRACE
NTAPI
RtlGetUnloadEventTrace(VOID)
{
    /* Just return a pointer to an array, according to MSDN */
    return RtlpUnloadEventTrace;
}

/*
 * The size of an entry, the number of entries, and the address of the
 * pointer to the array of entries.
 */
VOID
NTAPI
RtlGetUnloadEventTraceEx(
    _Out_ PULONG *ElementSize,
    _Out_ PULONG *ElementCount,
    _Out_ PVOID *EventTrace)
{
    *ElementSize = &RtlpUnloadEventTraceSize;
    *ElementCount = &RtlpUnloadEventTraceCount;
    *EventTrace = (PVOID)&RtlpUnloadEventTraceArray;
}

#if (NTDDI_VERSION >= NTDDI_VISTA)
/* The file version of an image, from its VS_FIXEDFILEINFO */
static
VOID
RtlpGetImageFileVersion(
    _In_ PVOID DllBase,
    _Out_ PULONG Version)
{
    LDR_RESOURCE_INFO ResourceInfo;
    PIMAGE_RESOURCE_DATA_ENTRY Entry;
    PUSHORT Data;
    ULONG Size, Offset;
    PULONG Fixed;

    Version[0] = Version[1] = 0;

    ResourceInfo.Type = 16; /* RT_VERSION */
    ResourceInfo.Name = 1;  /* VS_VERSION_INFO */
    ResourceInfo.Language = 0;
    if (!NT_SUCCESS(LdrFindResource_U(DllBase, &ResourceInfo, RESOURCE_DATA_LEVEL, &Entry)) ||
        !NT_SUCCESS(LdrAccessResource(DllBase, Entry, (PVOID *)&Data, &Size)))
    {
        return;
    }

    /* wLength, wValueLength, wType, L"VS_VERSION_INFO", then the value
       aligned to 32 bits: dwSignature, dwStrucVersion, dwFileVersionMS/LS */
    Offset = ALIGN_UP_BY(3 * sizeof(USHORT) + sizeof(L"VS_VERSION_INFO"), sizeof(ULONG));
    if (Size < Offset + 4 * sizeof(ULONG) || Data[1] < 4 * sizeof(ULONG))
        return;
    Fixed = (PULONG)((PUCHAR)Data + Offset);
    if (Fixed[0] != 0xFEEF04BD)
        return;
    Version[0] = Fixed[2];
    Version[1] = Fixed[3];
}
#endif

VOID
NTAPI
LdrpRecordUnloadEvent(_In_ PLDR_DATA_TABLE_ENTRY LdrEntry)
{
    PIMAGE_NT_HEADERS NtHeaders;
    UINT Sequence = RtlpUnloadEventTraceIndex++;
    UINT Index = Sequence % RTL_UNLOAD_EVENT_TRACE_NUMBER;
    USHORT StringLen;

    DPRINT("LdrpRecordUnloadEvent(%wZ, %p - %p)\n", &LdrEntry->BaseDllName, LdrEntry->DllBase,
        (ULONG_PTR)LdrEntry->DllBase + LdrEntry->SizeOfImage);

    RtlpUnloadEventTrace[Index].BaseAddress = LdrEntry->DllBase;
    RtlpUnloadEventTrace[Index].SizeOfImage = LdrEntry->SizeOfImage;
    RtlpUnloadEventTrace[Index].Sequence = Sequence;

    NtHeaders = RtlImageNtHeader(LdrEntry->DllBase);

    if (NtHeaders)
    {
        RtlpUnloadEventTrace[Index].TimeDateStamp = NtHeaders->FileHeader.TimeDateStamp;
        RtlpUnloadEventTrace[Index].CheckSum = NtHeaders->OptionalHeader.CheckSum;
    }
    else
    {
        RtlpUnloadEventTrace[Index].TimeDateStamp = 0;
        RtlpUnloadEventTrace[Index].CheckSum = 0;
    }

    StringLen = min(LdrEntry->BaseDllName.Length / sizeof(WCHAR), RTL_NUMBER_OF(RtlpUnloadEventTrace[Index].ImageName));
    RtlCopyMemory(RtlpUnloadEventTrace[Index].ImageName, LdrEntry->BaseDllName.Buffer, StringLen * sizeof(WCHAR));
    if (StringLen < RTL_NUMBER_OF(RtlpUnloadEventTrace[Index].ImageName))
        RtlpUnloadEventTrace[Index].ImageName[StringLen] = 0;

#if (NTDDI_VERSION >= NTDDI_VISTA)
    RtlpGetImageFileVersion(LdrEntry->DllBase, RtlpUnloadEventTrace[Index].Version);
#endif
}

BOOLEAN
NTAPI
RtlTraceDatabaseAdd(IN PRTL_TRACE_DATABASE Database,
                    IN ULONG Count,
                    IN PVOID *Trace,
                    OUT OPTIONAL PRTL_TRACE_BLOCK *TraceBlock)
{
    UNIMPLEMENTED;
    return FALSE;
}

PRTL_TRACE_DATABASE
NTAPI
RtlTraceDatabaseCreate(IN ULONG Buckets,
                       IN OPTIONAL SIZE_T MaximumSize,
                       IN ULONG Flags,
                       IN ULONG Tag,
                       IN OPTIONAL RTL_TRACE_HASH_FUNCTION HashFunction)
{
    UNIMPLEMENTED;
    return NULL;
}

BOOLEAN
NTAPI
RtlTraceDatabaseDestroy(IN PRTL_TRACE_DATABASE Database)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOLEAN
NTAPI
RtlTraceDatabaseEnumerate(IN PRTL_TRACE_DATABASE Database,
                          IN PRTL_TRACE_ENUMERATE TraceEnumerate,
                          IN OUT PRTL_TRACE_BLOCK *TraceBlock)
{
    UNIMPLEMENTED;
    return FALSE;
}


BOOLEAN
NTAPI
RtlTraceDatabaseFind(IN PRTL_TRACE_DATABASE Database,
                     IN ULONG Count,
                     IN PVOID *Trace,
                     OUT OPTIONAL PRTL_TRACE_BLOCK *TraceBlock)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOLEAN
NTAPI
RtlTraceDatabaseLock(IN PRTL_TRACE_DATABASE Database)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOLEAN
NTAPI
RtlTraceDatabaseUnlock(IN PRTL_TRACE_DATABASE Database)
{
    UNIMPLEMENTED;
    return FALSE;
}

BOOLEAN
NTAPI
RtlTraceDatabaseValidate(IN PRTL_TRACE_DATABASE Database)
{
    UNIMPLEMENTED;
    return FALSE;
}
