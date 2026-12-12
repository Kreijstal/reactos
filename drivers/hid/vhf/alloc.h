#pragma once

/* ExAllocatePool2 zeroes allocations by default. Keep that contract on NT 5.2. */
static __inline PVOID
VhfAllocate(_In_ SIZE_T Size, _In_ ULONG Tag)
{
    PVOID Data = ExAllocatePoolWithTag(NonPagedPool, Size, Tag);
    if (Data)
        RtlZeroMemory(Data, Size);
    return Data;
}
