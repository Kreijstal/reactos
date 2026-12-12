/*
 * PROJECT: ReactOS NT Library
 * LICENSE: GPL-2.0-or-later
 * PURPOSE: ARM64 WoW64 guest context and initial 32-bit NTDLL mapping
 */
#include <ntdll.h>

/* Wine's winternl.h (Windows 10 2004) and the FEX Windows front end
 * share this prefix. All guest addresses occupy 64-bit slots. */
typedef struct
{
    ULONG Size;
    ULONG Reserved[3];
    ULONG64 Reserved2;
    ULONG64 LdrInitializeThunk;
    ULONG64 KiUserExceptionDispatcher;
    ULONG64 KiUserApcDispatcher;
    ULONG64 KiUserCallbackDispatcher;
    ULONG64 RtlUserThreadStart;
    ULONG64 RtlpQueryProcessDebugInformationRemote;
    ULONG64 NtdllHandle;
    ULONG64 GuestInitBlock;
    ULONG64 RtlpFreezeTimeBias;
} WOW64_INIT_BLOCK;

C_ASSERT(FIELD_OFFSET(WOW64_INIT_BLOCK, NtdllHandle) == 0x48);
WOW64_INIT_BLOCK LdrSystemDllInitBlock = { sizeof(WOW64_INIT_BLOCK) };

typedef struct
{
    USHORT Flags;
    USHORT Machine;
    WOW64_CONTEXT Context;
    PVOID ContextEx;
} WOW64_CPU_STORAGE;

typedef struct
{
    PVOID Context;
    PVOID ContextEx;
    PVOID ContextFlagsLocation;
    PVOID CpuReserved;
    ULONG ContextFlag;
    USHORT Machine;
    USHORT Reserved;
    ULONG64 Unknown;
} WOW64_CPU_AREA;

C_ASSERT(FIELD_OFFSET(WOW64_CPU_STORAGE, Context) == 4);
C_ASSERT(FIELD_OFFSET(WOW64_CPU_STORAGE, ContextEx) == 720);

NTSTATUS NTAPI
RtlWow64GetCpuAreaInfo(WOW64_CPU_STORAGE *Cpu, ULONG Reserved, WOW64_CPU_AREA *Info)
{
    UNREFERENCED_PARAMETER(Reserved);
    if (!Cpu || !Info || Cpu->Machine != IMAGE_FILE_MACHINE_I386)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->Context = &Cpu->Context;
    Info->ContextEx = &Cpu->ContextEx;
    Info->ContextFlagsLocation = &Cpu->Context.ContextFlags;
    Info->CpuReserved = Cpu;
    Info->ContextFlag = WOW64_CONTEXT_i386;
    Info->Machine = Cpu->Machine;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
LdrpGetGuestCpuArea(PUSHORT Machine, PVOID *Context, PVOID *ContextEx)
{
    WOW64_CPU_AREA Info;
    /* Native processes may have an unrelated TlsAlloc value in slot 1. */
    if (!LdrSystemDllInitBlock.NtdllHandle ||
        !NT_SUCCESS(RtlWow64GetCpuAreaInfo(NtCurrentTeb()->TlsSlots[1], 0, &Info)))
        return STATUS_NOT_SUPPORTED;
    if (Machine)
        *Machine = Info.Machine;
    if (Context)
        *Context = Info.Context;
    if (ContextEx)
        *ContextEx = *(PVOID *)Info.ContextEx;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
RtlWow64GetThreadContext(HANDLE Thread, PWOW64_CONTEXT Context)
{
    return NtQueryInformationThread(Thread, ThreadWow64Context, Context, sizeof(*Context), NULL);
}

NTSTATUS NTAPI
RtlWow64SetThreadContext(HANDLE Thread, PWOW64_CONTEXT Context)
{
    return NtSetInformationThread(Thread, ThreadWow64Context, Context, sizeof(*Context));
}

NTSTATUS NTAPI
RtlWow64SuspendThread(HANDLE Thread, PULONG Count)
{
    return NtSuspendThread(Thread, Count);
}

/* The guest image is deliberately absent from the native loader's lists.
 * Look up only direct exports, without executing guest DLL initialization. */
PVOID NTAPI
RtlFindExportedRoutineByName(PVOID Base, PCSTR Name)
{
    PIMAGE_EXPORT_DIRECTORY Exports;
    PIMAGE_NT_HEADERS Headers;
    ULONG Size, Length, First, Last, Rva, Ordinal;
    PULONG Names, Functions;
    PUSHORT Ordinals;
    PUCHAR Image = Base;

    if (!Name || !(Headers = RtlImageNtHeader(Base)))
        return NULL;
    Size = Headers->OptionalHeader.SizeOfImage;
    Exports = RtlImageDirectoryEntryToData(Base, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &Length);
    if (!Exports || Length < sizeof(*Exports) || Length > Size ||
        (PUCHAR)Exports - Image > Size - Length)
        return NULL;

    if (Exports->AddressOfNames > Size || Exports->AddressOfNameOrdinals > Size ||
        Exports->AddressOfFunctions > Size ||
        Exports->NumberOfNames > (Size - Exports->AddressOfNames) / sizeof(ULONG) ||
        Exports->NumberOfNames > (Size - Exports->AddressOfNameOrdinals) / sizeof(USHORT) ||
        Exports->NumberOfFunctions > (Size - Exports->AddressOfFunctions) / sizeof(ULONG))
        return NULL;
    Names = (PULONG)(Image + Exports->AddressOfNames);
    Ordinals = (PUSHORT)(Image + Exports->AddressOfNameOrdinals);
    Functions = (PULONG)(Image + Exports->AddressOfFunctions);
    First = 0;
    Last = Exports->NumberOfNames;
    while (First < Last)
    {
        ULONG Index = First + (Last - First) / 2;
        INT Compare;
        Rva = Names[Index];
        if (Rva >= Size || !memchr(Image + Rva, 0, Size - Rva))
            return NULL;
        Compare = strcmp(Name, (PCSTR)(Image + Rva));
        if (Compare < 0)
            Last = Index;
        else if (Compare > 0)
            First = Index + 1;
        else
        {
            Ordinal = Ordinals[Index];
            if (Ordinal >= Exports->NumberOfFunctions)
                return NULL;
            Rva = Functions[Ordinal];
            if (!Rva || Rva >= Size ||
                (Image + Rva >= (PUCHAR)Exports && Image + Rva < (PUCHAR)Exports + Length))
                return NULL;
            return Image + Rva;
        }
    }
    return NULL;
}

/* LdrRelocateImageWithBias uses the host optional header layout. Use the
 * PE32 directory and preferred base for this image, with the RTL fixups. */
static NTSTATUS
LdrpRelocateGuestNtdll(PVOID Base, PIMAGE_NT_HEADERS32 Headers)
{
    ULONG Size = Headers->OptionalHeader.SizeOfImage;
    LONGLONG Delta = (LONGLONG)(ULONG_PTR)Base - Headers->OptionalHeader.ImageBase;
    PIMAGE_DATA_DIRECTORY Directory;
    PIMAGE_BASE_RELOCATION Block;
    ULONG Remaining, Count;
    NTSTATUS Status;

    if (!Delta)
        return STATUS_SUCCESS;
    if ((Headers->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED) ||
        Headers->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_BASERELOC)
        return STATUS_CONFLICTING_ADDRESSES;

    Directory = &Headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    Remaining = Directory->Size;
    if (!Remaining || Directory->VirtualAddress >= Size ||
        Remaining > Size - Directory->VirtualAddress)
        return STATUS_INVALID_IMAGE_FORMAT;

    Status = LdrpSetProtection(Base, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    Block = (PIMAGE_BASE_RELOCATION)((PUCHAR)Base + Directory->VirtualAddress);
    while (Remaining)
    {
        if (Remaining < sizeof(*Block) || Block->SizeOfBlock < sizeof(*Block) ||
            Block->SizeOfBlock > Remaining || (Block->SizeOfBlock & 1) ||
            Block->VirtualAddress >= Size)
            return STATUS_INVALID_IMAGE_FORMAT;
        Count = (Block->SizeOfBlock - sizeof(*Block)) / sizeof(USHORT);
        Remaining -= Block->SizeOfBlock;
        Block = LdrProcessRelocationBlockLongLong((ULONG_PTR)Base + Block->VirtualAddress,
                                                   Count, (PUSHORT)(Block + 1), Delta);
        if (!Block)
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    return LdrpSetProtection(Base, TRUE);
}

NTSTATUS NTAPI
LdrpInitializeGuestNtdll(VOID)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(L"\\SystemRoot\\SysWOW64\\ntdll.dll");
    WOW64_INIT_BLOCK Block = { sizeof(Block) };
    PIMAGE_NT_HEADERS32 Headers;
    PVOID Base = NULL;
    SIZE_T Size = 0;
    HANDLE Section;
    NTSTATUS Status;

    Status = LdrpCreateDllSection(&Path, NULL, NULL, &Section);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtMapViewOfSection(Section, NtCurrentProcess(), &Base, 1, 0,
                                NULL, &Size, ViewShare, 0, PAGE_READWRITE);
    NtClose(Section);
    if (!NT_SUCCESS(Status))
        return Status;

    Headers = (PIMAGE_NT_HEADERS32)RtlImageNtHeader(Base);
    Status = STATUS_INVALID_IMAGE_FORMAT;
    if (!Headers || Headers->FileHeader.Machine != IMAGE_FILE_MACHINE_I386 ||
        Headers->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
        Headers->OptionalHeader.SizeOfImage > Size ||
        (ULONG_PTR)Base + Size > 0x80000000ULL)
        goto Fail;

    Status = LdrpRelocateGuestNtdll(Base, Headers);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Block.NtdllHandle = (ULONG_PTR)Base;
#define GUEST_PROC(Name) Block.Name = (ULONG_PTR)RtlFindExportedRoutineByName(Base, #Name)
    GUEST_PROC(LdrInitializeThunk);
    GUEST_PROC(KiUserExceptionDispatcher);
    GUEST_PROC(KiUserApcDispatcher);
    GUEST_PROC(KiUserCallbackDispatcher);
    GUEST_PROC(RtlUserThreadStart);
    GUEST_PROC(RtlpQueryProcessDebugInformationRemote);
    GUEST_PROC(RtlpFreezeTimeBias);
#undef GUEST_PROC
    Block.GuestInitBlock = (ULONG_PTR)RtlFindExportedRoutineByName(Base, "LdrSystemDllInitBlock");
    if (!Block.LdrInitializeThunk || !Block.KiUserExceptionDispatcher ||
        !Block.KiUserApcDispatcher || !Block.KiUserCallbackDispatcher || !Block.RtlUserThreadStart)
    {
        Status = STATUS_ENTRYPOINT_NOT_FOUND;
        goto Fail;
    }
    LdrSystemDllInitBlock = Block;
    return STATUS_SUCCESS;

Fail:
    NtUnmapViewOfSection(NtCurrentProcess(), Base);
    return Status;
}

/* FEX uses the CRT errno address before its own thread setup. Reserve
 * the same slot in the loader bitmap before loading any native DLLs. */
int * __cdecl
_errno(void)
{
    return (int *)&NtCurrentTeb()->TlsSlots[16];
}

NTSTATUS NTAPI
LdrGetDllFullName(PVOID Module, PUNICODE_STRING Name)
{
    PLDR_DATA_TABLE_ENTRY Entry;
    NTSTATUS Status = STATUS_DLL_NOT_FOUND;
    PPEB Peb = NtCurrentPeb();

    if (!Name || (!Name->Buffer && Name->MaximumLength))
        return STATUS_INVALID_PARAMETER;
    if (!Peb->Ldr)
        return STATUS_DLL_NOT_FOUND;
    if (!Module)
        Module = Peb->ImageBaseAddress;

    RtlEnterCriticalSection(&LdrpLoaderLock);
    _SEH2_TRY
    {
        if (LdrpCheckForLoadedDllHandle(Module, &Entry))
        {
            Status = Name->MaximumLength < Entry->FullDllName.Length + sizeof(WCHAR) ?
                     STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
            RtlCopyUnicodeString(Name, &Entry->FullDllName);
        }
    }
    _SEH2_FINALLY
    {
        RtlLeaveCriticalSection(&LdrpLoaderLock);
    }
    _SEH2_END;
    return Status;
}
