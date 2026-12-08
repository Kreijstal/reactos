/*
 * PROJECT:     ReactOS kernel profiler
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Sample call stacks on the profile interrupt
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * On each profile interrupt (KeStartProfileSampling) this records the
 * interrupted program counter, IRQL, processor, thread and process, the
 * kernel call stack, and the user mode call stack of the thread, into a ring
 * buffer per processor that kprof.exe drains.
 *
 * The routine runs at profile IRQL, possibly with any lock of the
 * interrupted code held, so it cannot use RtlLookupFunctionEntry (it takes
 * the loaded module list lock) and must not fault: RtlVirtualUnwind reads
 * the unwind data and the stack without checking them. It unwinds with the
 * same algorithm, looking up the functions in its own table of images (kept
 * up to date with image load notifications), and reads every byte through
 * KprofRead, which only reads resident pages. A frame whose unwind data or
 * stack is not resident ends the stack.
 */

#include <ntifs.h>
#include <ndk/ketypes.h>
#include <ndk/kefuncs.h>
#include <ndk/ldrtypes.h>
#include <ndk/pstypes.h>
#include <ndk/exfuncs.h>
#include <ndk/extypes.h>
#include <ndk/psfuncs.h>
#include <reactos/kprof.h>

#define NDEBUG
#include <debug.h>

/* The unwinder below reads x64 unwind data */
#ifndef _M_AMD64
#error kprofdrv only supports x64
#endif

#define TAG_KPROF 'forK'

#define KPROF_MAX_IMAGES        16384
#define KPROF_MAX_PROCESSES     1024
#define KPROF_DEFAULT_BUFFER    (4 * 1024 * 1024)
#define KPROF_MIN_BUFFER        (64 * 1024)
#define KPROF_MAX_BUFFER        (64 * 1024 * 1024)
#define KPROF_NO_INDEX          MAXULONG

/* An image the unwinder can find functions in */
typedef struct _KPROF_IMAGE_ENTRY
{
    ULONG_PTR Base;
    ULONG_PTR End;
    ULONG ExceptionRva;
    ULONG ExceptionSize;
    ULONG Next;
} KPROF_IMAGE_ENTRY, *PKPROF_IMAGE_ENTRY;

/* The user mode images of a process, kernel images in slot 0 */
typedef struct _KPROF_PROCESS_SLOT
{
    HANDLE ProcessId;
    volatile ULONG FirstImage;
} KPROF_PROCESS_SLOT, *PKPROF_PROCESS_SLOT;

#define KPROF_DEAD_PROCESS ((HANDLE)(LONG_PTR)-1)

typedef struct _KPROF_CPU
{
    PUCHAR Buffer;
    ULONG Size;
    volatile ULONGLONG Head;
    volatile ULONGLONG Tail;
    ULONGLONG Samples;
    ULONGLONG Filtered;
    ULONGLONG Dropped;
    ULONGLONG KernelStops;
    ULONGLONG UserStops;
    /* The sample being built */
    union
    {
        KPROF_SAMPLE Sample;
        UCHAR SampleSpace[FIELD_OFFSET(KPROF_SAMPLE, Frames) + 2 * KPROF_MAX_FRAMES * sizeof(ULONGLONG)];
    };
} KPROF_CPU, *PKPROF_CPU;

/* A register context for unwinding: the 16 integer registers, by number */
typedef struct _KPROF_CONTEXT
{
    ULONG64 Rip;
    ULONG64 Reg[16];
} KPROF_CONTEXT, *PKPROF_CONTEXT;

#define REG_RSP 4
#define REG_RBP 5

/* x64 unwind data, as RtlVirtualUnwind reads it */
#define UWOP_PUSH_NONVOL        0
#define UWOP_ALLOC_LARGE        1
#define UWOP_ALLOC_SMALL        2
#define UWOP_SET_FPREG          3
#define UWOP_SAVE_NONVOL        4
#define UWOP_SAVE_NONVOL_FAR    5
#define UWOP_PUSH_MACHFRAME     10

#ifndef UNW_FLAG_CHAININFO
#define UNW_FLAG_CHAININFO      0x4
#endif

typedef union _UNWIND_CODE
{
    struct
    {
        UCHAR CodeOffset;
        UCHAR UnwindOp:4;
        UCHAR OpInfo:4;
    };
    USHORT FrameOffset;
} UNWIND_CODE, *PUNWIND_CODE;

NTKERNELAPI
PPEB
NTAPI
PsGetProcessPeb(
    _In_ PEPROCESS Process);

NTKERNELAPI
PCHAR
NTAPI
PsGetProcessImageFileName(
    _In_ PEPROCESS Process);

static PDEVICE_OBJECT KprofDevice;
static FAST_MUTEX KprofMutex;
static BOOLEAN KprofActive;
static BOOLEAN KprofNotifyRegistered;
static BOOLEAN KprofProcessNotifyRegistered;
static volatile BOOLEAN KprofTracking;

static KPROF_START KprofConfig;
static ULONG KprofCpuCount;
static PKPROF_CPU KprofCpus;

static KSPIN_LOCK KprofImageLock;
static PKPROF_IMAGE_ENTRY KprofImages;
static volatile ULONG KprofImageCount;
static PKPROF_PROCESS_SLOT KprofProcesses;
static volatile ULONG KprofProcessCount;

/* RING BUFFERS ***************************************************************/

/* Producer: this processor, at profile IRQL or above */
static
BOOLEAN
KprofWriteRecord(
    _In_ PKPROF_CPU Cpu,
    _In_ PKPROF_RECORD Record)
{
    ULONG Length = Record->Size, Position, ToEnd;
    ULONGLONG Head = Cpu->Head, Free;
    PKPROF_RECORD Pad;

    ASSERT((Length & 7) == 0);
    Free = Cpu->Size - (Head - Cpu->Tail);
    Position = (ULONG)(Head % Cpu->Size);
    ToEnd = Cpu->Size - Position;

    /* Records do not wrap: pad to the end of the buffer first */
    if (ToEnd < Length)
    {
        if (Free < (ULONGLONG)ToEnd + Length)
        {
            Cpu->Dropped++;
            return FALSE;
        }
        Pad = (PKPROF_RECORD)(Cpu->Buffer + Position);
        Pad->Size = (USHORT)min(ToEnd, 0xFFF8);
        Pad->Type = KPROF_RECORD_PAD;
        /* A pad longer than a record can say is never needed: records are
         * at most a few KB, and the buffer is a multiple of them */
        Head += ToEnd;
        Position = 0;
        Free -= ToEnd;
    }

    if (Free < Length)
    {
        Cpu->Dropped++;
        return FALSE;
    }

    RtlCopyMemory(Cpu->Buffer + Position, Record, Length);
    KeMemoryBarrier();
    Cpu->Head = Head + Length;
    return TRUE;
}

/* Write a record at passive level, into the buffer of the current processor */
static
VOID
KprofWriteRecordFromPassive(
    _In_ PKPROF_RECORD Record)
{
    KIRQL OldIrql;

    /* Above the profile interrupt, so it cannot write at the same time */
    KeRaiseIrql(HIGH_LEVEL, &OldIrql);
    if (KprofCpus)
        KprofWriteRecord(&KprofCpus[KeGetCurrentPrcb()->Number], Record);
    KeLowerIrql(OldIrql);
}

/* Consumer: copy whole records into Output, under KprofMutex */
static
ULONG
KprofReadRecords(
    _Out_writes_bytes_(OutputLength) PUCHAR Output,
    _In_ ULONG OutputLength)
{
    ULONG i, Done = 0, Position;
    ULONGLONG Head, Tail;
    PKPROF_RECORD Record;
    PKPROF_CPU Cpu;

    for (i = 0; i < KprofCpuCount; i++)
    {
        Cpu = &KprofCpus[i];
        Head = Cpu->Head;
        KeMemoryBarrier();
        Tail = Cpu->Tail;

        while (Tail < Head)
        {
            Position = (ULONG)(Tail % Cpu->Size);
            Record = (PKPROF_RECORD)(Cpu->Buffer + Position);
            if (Record->Type == KPROF_RECORD_PAD)
            {
                Tail += Cpu->Size - Position;
                continue;
            }
            if (Done + Record->Size > OutputLength)
                break;
            RtlCopyMemory(Output + Done, Record, Record->Size);
            Done += Record->Size;
            Tail += Record->Size;
        }

        KeMemoryBarrier();
        Cpu->Tail = Tail;
    }

    return Done;
}

/* SAFE MEMORY ACCESS *********************************************************/

static
BOOLEAN
KprofIsReadable(
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    ULONG_PTR Page, Last;

    if (Length == 0)
        return TRUE;
    if (Address + Length < Address)
        return FALSE;

#ifdef _M_AMD64
    /* Canonical addresses only; MmIsAddressValid would compute nonsense */
    if ((Address + Length - 1 > 0x00007FFFFFFFFFFFULL) && (Address < 0xFFFF800000000000ULL))
        return FALSE;
#endif

    Last = (Address + Length - 1) & ~(ULONG_PTR)(PAGE_SIZE - 1);
    for (Page = Address & ~(ULONG_PTR)(PAGE_SIZE - 1); ; Page += PAGE_SIZE)
    {
        if (!MmIsAddressValid((PVOID)Page))
            return FALSE;
        if (Page == Last)
            break;
    }

    return TRUE;
}

static
BOOLEAN
KprofRead(
    _Out_writes_bytes_(Length) PVOID Destination,
    _In_ ULONG_PTR Address,
    _In_ SIZE_T Length)
{
    if (!KprofIsReadable(Address, Length))
        return FALSE;
    RtlCopyMemory(Destination, (PVOID)Address, Length);
    return TRUE;
}

/* IMAGE TABLE ****************************************************************/

static
ULONG
KprofFindProcessSlot(
    _In_ HANDLE ProcessId)
{
    ULONG i, Count = KprofProcessCount;

    for (i = 0; i < Count; i++)
    {
        if (KprofProcesses[i].ProcessId == ProcessId)
            return i;
    }
    return KPROF_NO_INDEX;
}

/* Add an image the unwinder can look up. ExceptionRva/Size: its .pdata */
static
VOID
KprofAddImage(
    _In_ HANDLE ProcessId,
    _In_ ULONG_PTR Base,
    _In_ SIZE_T Size,
    _In_ ULONG ExceptionRva,
    _In_ ULONG ExceptionSize)
{
    PKPROF_IMAGE_ENTRY Image;
    ULONG Slot, Index;
    KIRQL OldIrql;

    if (!KprofImages)
        return;

    KeAcquireSpinLock(&KprofImageLock, &OldIrql);

    Slot = KprofFindProcessSlot(ProcessId);
    if ((Slot == KPROF_NO_INDEX) && (KprofProcessCount < KPROF_MAX_PROCESSES))
    {
        Slot = KprofProcessCount;
        KprofProcesses[Slot].ProcessId = ProcessId;
        KprofProcesses[Slot].FirstImage = KPROF_NO_INDEX;
        KeMemoryBarrier();
        KprofProcessCount = Slot + 1;
    }

    if ((Slot != KPROF_NO_INDEX) && (KprofImageCount < KPROF_MAX_IMAGES))
    {
        /* Fill the entry, then publish it at the head of the list */
        Index = KprofImageCount;
        Image = &KprofImages[Index];
        Image->Base = Base;
        Image->End = Base + Size;
        Image->ExceptionRva = ExceptionRva;
        Image->ExceptionSize = ExceptionSize;
        Image->Next = KprofProcesses[Slot].FirstImage;
        KprofImageCount = Index + 1;
        KeMemoryBarrier();
        KprofProcesses[Slot].FirstImage = Index;
    }

    KeReleaseSpinLock(&KprofImageLock, OldIrql);
}

static
PKPROF_IMAGE_ENTRY
KprofLookupImage(
    _In_ HANDLE ProcessId,
    _In_ ULONG_PTR Pc)
{
    ULONG Slot, Index;
    PKPROF_IMAGE_ENTRY Image;

    Slot = KprofFindProcessSlot(Pc >= (ULONG_PTR)MmSystemRangeStart ? NULL : ProcessId);
    if (Slot == KPROF_NO_INDEX)
        return NULL;

    for (Index = KprofProcesses[Slot].FirstImage; Index != KPROF_NO_INDEX; Index = Image->Next)
    {
        Image = &KprofImages[Index];
        if ((Pc >= Image->Base) && (Pc < Image->End))
            return Image;
    }
    return NULL;
}

/* Read where an image keeps its exception directory. Passive level, in the
 * address space of the image. */
static
VOID
KprofGetExceptionDirectory(
    _In_ ULONG_PTR Base,
    _Out_ PULONG Rva,
    _Out_ PULONG Size)
{
    PIMAGE_DOS_HEADER DosHeader = (PIMAGE_DOS_HEADER)Base;
    PIMAGE_NT_HEADERS64 NtHeaders;
    PIMAGE_DATA_DIRECTORY Directory;

    *Rva = *Size = 0;

    _SEH2_TRY
    {
        if (Base < (ULONG_PTR)MmSystemRangeStart)
            ProbeForRead(DosHeader, sizeof(*DosHeader), 1);
        if (DosHeader->e_magic != IMAGE_DOS_SIGNATURE)
            _SEH2_LEAVE;
        NtHeaders = (PIMAGE_NT_HEADERS64)(Base + DosHeader->e_lfanew);
        if (Base < (ULONG_PTR)MmSystemRangeStart)
            ProbeForRead(NtHeaders, sizeof(*NtHeaders), 1);
        if ((NtHeaders->Signature != IMAGE_NT_SIGNATURE) ||
            (NtHeaders->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) ||
            (NtHeaders->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION))
        {
            _SEH2_LEAVE;
        }
        Directory = &NtHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
        *Rva = Directory->VirtualAddress;
        *Size = Directory->Size;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        *Rva = *Size = 0;
    }
    _SEH2_END;
}

/*
 * Make the unwind data of a user mode image resident in this process: the
 * exception directory, and the unwind information of each function. Passive
 * level, in the address space of the image.
 */
static
VOID
KprofPrefaultUnwindData(
    _In_ ULONG_PTR Base,
    _In_ ULONG ExceptionRva,
    _In_ ULONG ExceptionSize)
{
    PRUNTIME_FUNCTION Table = (PRUNTIME_FUNCTION)(Base + ExceptionRva);
    ULONG Count = ExceptionSize / sizeof(RUNTIME_FUNCTION), i;
    ULONG_PTR Address, Page, LastPage = 0;
    volatile UCHAR Touch;

    if (!ExceptionSize || (KprofConfig.Flags & KPROF_FLAG_NO_PREFAULT))
        return;

    _SEH2_TRY
    {
        ProbeForRead(Table, ExceptionSize, sizeof(ULONG));
        for (Address = (ULONG_PTR)Table; Address < (ULONG_PTR)Table + ExceptionSize; Address = Page + PAGE_SIZE)
        {
            Touch = *(volatile UCHAR *)Address;
            Page = Address & ~(ULONG_PTR)(PAGE_SIZE - 1);
        }

        for (i = 0; i < Count; i++)
        {
            /* The header, and the codes after it, which may cross a page */
            Address = Base + (Table[i].UnwindData & ~1UL);
            Page = Address & ~(ULONG_PTR)(PAGE_SIZE - 1);
            if (Page != LastPage)
            {
                ProbeForRead((PVOID)Address, 4, 1);
                Touch = *(volatile UCHAR *)Address;
                LastPage = Page;
            }
            Address += 4 + 2 * ((PUCHAR)Address)[2] + sizeof(RUNTIME_FUNCTION);
            Page = Address & ~(ULONG_PTR)(PAGE_SIZE - 1);
            if (Page != LastPage)
            {
                ProbeForRead((PVOID)Address, 1, 1);
                Touch = *(volatile UCHAR *)Address;
                LastPage = Page;
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        NOTHING;
    }
    _SEH2_END;

    UNREFERENCED_PARAMETER(Touch);
}

/* Record an image in the sample stream */
static
VOID
KprofEmitImage(
    _In_ HANDLE ProcessId,
    _In_ ULONG_PTR Base,
    _In_ SIZE_T Size,
    _In_opt_ PCWSTR Name,
    _In_ USHORT NameLength)
{
    struct
    {
        KPROF_IMAGE Image;
        WCHAR Space[260];
    } Record;
    ULONG Length;

    NameLength = min(NameLength, sizeof(Record.Space));
    RtlZeroMemory(&Record, sizeof(Record));
    Record.Image.Header.Type = KPROF_RECORD_IMAGE;
    Record.Image.ProcessId = HandleToUlong(ProcessId);
    Record.Image.Base = Base;
    Record.Image.Size = Size;
    Record.Image.Time = KeQueryInterruptTime();
    Record.Image.NameLength = NameLength;
    if (Name && NameLength)
    {
        _SEH2_TRY
        {
            RtlCopyMemory(Record.Image.Name, Name, NameLength);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Record.Image.NameLength = NameLength = 0;
        }
        _SEH2_END;
    }

    Length = FIELD_OFFSET(KPROF_IMAGE, Name) + NameLength;
    Record.Image.Header.Size = (USHORT)ALIGN_UP_BY(Length, 8);
    KprofWriteRecordFromPassive(&Record.Image.Header);
}

static
VOID
NTAPI
KprofLoadImageNotify(
    _In_opt_ PUNICODE_STRING FullImageName,
    _In_ HANDLE ProcessId,
    _In_ PIMAGE_INFO ImageInfo)
{
    ULONG Rva, Size;
    BOOLEAN Kernel = ((ULONG_PTR)ImageInfo->ImageBase >= (ULONG_PTR)MmSystemRangeStart);

    if (!KprofTracking)
        return;

    /* User mode images are mapped into the current process */
    KprofGetExceptionDirectory((ULONG_PTR)ImageInfo->ImageBase, &Rva, &Size);
    if (!Kernel)
        KprofPrefaultUnwindData((ULONG_PTR)ImageInfo->ImageBase, Rva, Size);
    KprofAddImage(Kernel ? NULL : ProcessId, (ULONG_PTR)ImageInfo->ImageBase, ImageInfo->ImageSize, Rva, Size);
    KprofEmitImage(Kernel ? NULL : ProcessId,
                   (ULONG_PTR)ImageInfo->ImageBase,
                   ImageInfo->ImageSize,
                   FullImageName ? FullImageName->Buffer : NULL,
                   FullImageName ? FullImageName->Length : 0);
}

static
VOID
NTAPI
KprofProcessNotify(
    _In_ HANDLE ParentId,
    _In_ HANDLE ProcessId,
    _In_ BOOLEAN Create)
{
    ULONG Slot;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(ParentId);

    /* Forget the images of an exited process, its ID may come back */
    if (Create || !KprofProcesses)
        return;

    KeAcquireSpinLock(&KprofImageLock, &OldIrql);
    Slot = KprofFindProcessSlot(ProcessId);
    if (Slot != KPROF_NO_INDEX)
        KprofProcesses[Slot].ProcessId = KPROF_DEAD_PROCESS;
    KeReleaseSpinLock(&KprofImageLock, OldIrql);
}

/* Add the drivers that are loaded already */
static
VOID
KprofAddKernelImages(VOID)
{
    PRTL_PROCESS_MODULES Modules;
    PRTL_PROCESS_MODULE_INFORMATION Module;
    ULONG Length = 0x10000, i, Rva, Size;
    NTSTATUS Status;
    WCHAR Name[256];
    ULONG NameLength;

    for (;;)
    {
        Modules = ExAllocatePoolWithTag(PagedPool, Length, TAG_KPROF);
        if (!Modules)
            return;
        Status = ZwQuerySystemInformation(SystemModuleInformation, Modules, Length, &Length);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        ExFreePoolWithTag(Modules, TAG_KPROF);
        Length += 0x1000;
    }

    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < Modules->NumberOfModules; i++)
        {
            Module = &Modules->Modules[i];
            KprofGetExceptionDirectory((ULONG_PTR)Module->ImageBase, &Rva, &Size);
            KprofAddImage(NULL, (ULONG_PTR)Module->ImageBase, Module->ImageSize, Rva, Size);

            for (NameLength = 0; (NameLength < RTL_NUMBER_OF(Name) - 1) && Module->FullPathName[NameLength]; NameLength++)
                Name[NameLength] = Module->FullPathName[NameLength];
            KprofEmitImage(NULL, (ULONG_PTR)Module->ImageBase, Module->ImageSize, Name, (USHORT)(NameLength * sizeof(WCHAR)));
        }
    }

    ExFreePoolWithTag(Modules, TAG_KPROF);
}

/* Add the user mode modules of a running process, from its loader lists */
static
VOID
KprofAddProcessImages(
    _In_ HANDLE ProcessId)
{
    PEPROCESS Process;
    KAPC_STATE ApcState;
    PPEB Peb;
    PPEB_LDR_DATA Ldr;
    PLIST_ENTRY Head, Entry;
    PLDR_DATA_TABLE_ENTRY Module;
    ULONG Rva, Size, Count = 0;
    ULONG_PTR Base;
    SIZE_T ImageSize;
    WCHAR Name[260];
    USHORT NameLength;

    if (!NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &Process)))
        return;

    Peb = PsGetProcessPeb(Process);
    if (!Peb)
    {
        ObDereferenceObject(Process);
        return;
    }

    KeStackAttachProcess((PKPROCESS)Process, &ApcState);
    _SEH2_TRY
    {
        ProbeForRead(Peb, sizeof(*Peb), sizeof(PVOID));
        Ldr = Peb->Ldr;
        if (Ldr)
        {
            ProbeForRead(Ldr, sizeof(*Ldr), sizeof(PVOID));
            Head = &Ldr->InLoadOrderModuleList;
            for (Entry = Head->Flink; (Entry != Head) && (Count < 1024); Entry = Entry->Flink, Count++)
            {
                Module = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
                ProbeForRead(Module, sizeof(*Module), sizeof(PVOID));
                Base = (ULONG_PTR)Module->DllBase;
                ImageSize = Module->SizeOfImage;
                NameLength = min(Module->FullDllName.Length, sizeof(Name));
                ProbeForRead(Module->FullDllName.Buffer, NameLength, sizeof(WCHAR));
                RtlCopyMemory(Name, Module->FullDllName.Buffer, NameLength);

                KprofGetExceptionDirectory(Base, &Rva, &Size);
                KprofPrefaultUnwindData(Base, Rva, Size);
                KprofAddImage(ProcessId, Base, ImageSize, Rva, Size);
                KprofEmitImage(ProcessId, Base, ImageSize, Name, NameLength);
            }
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        NOTHING;
    }
    _SEH2_END;
    KeUnstackDetachProcess(&ApcState);

    ObDereferenceObject(Process);
}

static
VOID
KprofAddUserImages(VOID)
{
    PSYSTEM_PROCESS_INFORMATION Processes, Process;
    ULONG Length = 0x40000;
    NTSTATUS Status;

    for (;;)
    {
        Processes = ExAllocatePoolWithTag(PagedPool, Length, TAG_KPROF);
        if (!Processes)
            return;
        Status = ZwQuerySystemInformation(SystemProcessInformation, Processes, Length, NULL);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        ExFreePoolWithTag(Processes, TAG_KPROF);
        Length *= 2;
    }

    if (NT_SUCCESS(Status))
    {
        for (Process = Processes; ; Process = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Process + Process->NextEntryOffset))
        {
            if (Process->UniqueProcessId && (Process->UniqueProcessId != PsGetProcessId(PsInitialSystemProcess)))
                KprofAddProcessImages(Process->UniqueProcessId);
            if (!Process->NextEntryOffset)
                break;
        }
    }

    ExFreePoolWithTag(Processes, TAG_KPROF);
}

/* UNWINDING ******************************************************************/

#ifdef _M_AMD64

static
BOOLEAN
KprofLookupFunction(
    _In_ HANDLE ProcessId,
    _In_ ULONG64 Pc,
    _Out_ PULONG64 ImageBase,
    _Out_ PRUNTIME_FUNCTION Function,
    _Out_ PBOOLEAN Found)
{
    PKPROF_IMAGE_ENTRY Image;
    ULONG Low, High, Middle, Rva;
    ULONG_PTR Table;
    RUNTIME_FUNCTION Entry;

    *Found = FALSE;
    Image = KprofLookupImage(ProcessId, (ULONG_PTR)Pc);
    if (!Image || !Image->ExceptionSize)
        return FALSE;

    *ImageBase = Image->Base;
    Rva = (ULONG)(Pc - Image->Base);
    Table = Image->Base + Image->ExceptionRva;
    Low = 0;
    High = Image->ExceptionSize / sizeof(RUNTIME_FUNCTION);
    while (High > Low)
    {
        Middle = (Low + High) / 2;
        if (!KprofRead(&Entry, Table + Middle * sizeof(RUNTIME_FUNCTION), sizeof(Entry)))
            return FALSE;
        if (Rva < Entry.BeginAddress)
            High = Middle;
        else if (Rva >= Entry.EndAddress)
            Low = Middle + 1;
        else
        {
            *Function = Entry;
            *Found = TRUE;
            return TRUE;
        }
    }

    /* A leaf function, without unwind data */
    return TRUE;
}

static
ULONG
KprofUnwindOpSlots(
    _In_ UNWIND_CODE Code)
{
    static const UCHAR ExtraSlots[16] = { 0, 1, 0, 0, 1, 2, 1, 2, 1, 2, 0, 2, 0, 0, 0, 0 };

    if ((Code.UnwindOp == UWOP_ALLOC_LARGE) && Code.OpInfo)
        return 3;
    return ExtraSlots[Code.UnwindOp] + 1;
}

static
BOOLEAN
KprofPop(
    _Inout_ PKPROF_CONTEXT Context,
    _In_ ULONG Reg)
{
    ULONG64 Value;

    if (!KprofRead(&Value, Context->Reg[REG_RSP], sizeof(Value)))
        return FALSE;
    Context->Reg[Reg] = Value;
    Context->Reg[REG_RSP] += sizeof(Value);
    return TRUE;
}

/* Finish an epilog the program counter is in, as RtlpTryToUnwindEpilog does */
static
BOOLEAN
KprofTryUnwindEpilog(
    _Inout_ PKPROF_CONTEXT Context,
    _In_ ULONG64 ImageBase,
    _In_ PRUNTIME_FUNCTION Function)
{
    KPROF_CONTEXT Local = *Context;
    ULONG64 Pc = Context->Rip, End = ImageBase + Function->EndAddress - 1;
    UCHAR Code[8];
    ULONG Instr;
    UCHAR Reg, Mod;
    LONG Displacement;

    if (!KprofRead(Code, Pc, 4))
        return FALSE;
    Instr = *(PULONG)Code;

    if ((Instr & 0x00fffdff) == 0x00c48148)
    {
        if ((Instr & 0x0000ff00) == 0x8300)
        {
            /* add rsp, imm8 */
            Local.Reg[REG_RSP] += Instr >> 24;
            Pc += 4;
        }
        else
        {
            /* add rsp, imm32 */
            if (!KprofRead(&Displacement, Pc + 3, 4))
                return FALSE;
            Local.Reg[REG_RSP] += (ULONG)Displacement;
            Pc += 7;
        }
    }
    else if ((Instr & 0x38fffe) == 0x208d48)
    {
        /* lea rsp, [reg + disp] */
        Reg = ((Instr >> 16) & 0x7) + (Instr & 1) * 8;
        Local.Reg[REG_RSP] = Local.Reg[Reg];
        Mod = (Instr >> 22) & 0x3;
        if (Mod == 0)
        {
            Pc += 3;
        }
        else if (Mod == 1)
        {
            Local.Reg[REG_RSP] += (LONG)(CHAR)(Instr >> 24);
            Pc += 4;
        }
        else if (Mod == 2)
        {
            if (!KprofRead(&Displacement, Pc + 3, 4))
                return FALSE;
            Local.Reg[REG_RSP] += Displacement;
            Pc += 7;
        }
    }

    /* Pops up to the ret at the end of the function */
    while (Pc < End)
    {
        if (!KprofRead(Code, Pc, 2))
            return FALSE;
        if ((Code[0] & 0xf8) == 0x58)
        {
            if (!KprofPop(&Local, Code[0] & 0x7))
                return FALSE;
            Pc++;
            continue;
        }
        if ((Code[0] == 0x41) && ((Code[1] & 0xf8) == 0x58))
        {
            if (!KprofPop(&Local, (Code[1] & 0x7) + 8))
                return FALSE;
            Pc += 2;
            continue;
        }
        return FALSE;
    }

    if ((Pc != End) || !KprofRead(Code, Pc, 1) || (Code[0] != 0xc3))
        return FALSE;

    /* ret */
    if (!KprofRead(&Local.Rip, Local.Reg[REG_RSP], sizeof(ULONG64)))
        return FALSE;
    Local.Reg[REG_RSP] += sizeof(ULONG64);
    *Context = Local;
    return TRUE;
}

/*
 * One step of RtlVirtualUnwind, reading only resident memory. Returns FALSE
 * if it could not read something; Context is then partly unwound.
 * *TrapFrame receives the address of the trap frame when the function
 * pushed a machine frame (an interrupt or system call entry).
 */
static
BOOLEAN
KprofVirtualUnwind(
    _In_ HANDLE ProcessId,
    _Inout_ PKPROF_CONTEXT Context,
    _Out_ PULONG64 MachineFrame)
{
    RUNTIME_FUNCTION Function;
    ULONG64 ImageBase, UnwindAddress, Establisher, Value;
    BOOLEAN Found, Chained = FALSE;
    UCHAR Header[4];
    UNWIND_CODE Codes[256 + sizeof(RUNTIME_FUNCTION) / sizeof(UNWIND_CODE)];
    ULONG CodeOffset, Count, i, Offset;
    UCHAR Flags, SizeOfProlog, FrameRegister, FrameOffset;
    UNWIND_CODE Code;

    *MachineFrame = 0;

    if (!KprofLookupFunction(ProcessId, Context->Rip, &ImageBase, &Function, &Found))
        return FALSE;

    if (!Found)
    {
        /* Leaf function: the return address is on top of the stack */
        if (!KprofRead(&Context->Rip, Context->Reg[REG_RSP], sizeof(ULONG64)))
            return FALSE;
        Context->Reg[REG_RSP] += sizeof(ULONG64);
        return TRUE;
    }

    CodeOffset = (ULONG)(Context->Rip - ImageBase - Function.BeginAddress);

    for (;;)
    {
        /* An indirect entry points to the real one */
        UnwindAddress = ImageBase + (Function.UnwindData & ~1UL);
        if (Function.UnwindData & 1)
        {
            if (!KprofRead(&Function, UnwindAddress, sizeof(Function)))
                return FALSE;
            continue;
        }

        if (!KprofRead(Header, UnwindAddress, sizeof(Header)))
            return FALSE;
        Flags = Header[0] >> 3;
        SizeOfProlog = Header[1];
        Count = Header[2];
        FrameRegister = Header[3] & 0xF;
        FrameOffset = Header[3] >> 4;
        /* Codes, and the chained entry after them */
        if (!KprofRead(Codes, UnwindAddress + 4, ((Count + 1) & ~1) * sizeof(UNWIND_CODE) +
                       ((Flags & UNW_FLAG_CHAININFO) ? sizeof(RUNTIME_FUNCTION) : 0)))
        {
            return FALSE;
        }

        /* The frame base, as GetEstablisherFrame works it out */
        Establisher = Context->Reg[REG_RSP];
        if (FrameRegister)
        {
            if (Chained || (CodeOffset >= SizeOfProlog))
            {
                Establisher = Context->Reg[FrameRegister] - FrameOffset * 16;
            }
            else
            {
                for (i = 0; i < Count; i += KprofUnwindOpSlots(Codes[i]))
                {
                    if ((Codes[i].CodeOffset <= CodeOffset) && (Codes[i].UnwindOp == UWOP_SET_FPREG))
                    {
                        Establisher = Context->Reg[FrameRegister] - FrameOffset * 16;
                        break;
                    }
                }
            }
        }

        /* In an epilog the remaining instructions tell what to undo */
        if (!Chained && (CodeOffset > SizeOfProlog) && (Count > 0) &&
            KprofTryUnwindEpilog(Context, ImageBase, &Function))
        {
            return TRUE;
        }

        /* Skip what the prolog did not do yet */
        i = 0;
        if (!Chained)
        {
            while ((i < Count) && (Codes[i].CodeOffset > CodeOffset))
                i += KprofUnwindOpSlots(Codes[i]);
        }

        while (i < Count)
        {
            Code = Codes[i];
            switch (Code.UnwindOp)
            {
                case UWOP_PUSH_NONVOL:
                    if (!KprofPop(Context, Code.OpInfo))
                        return FALSE;
                    i++;
                    break;

                case UWOP_ALLOC_LARGE:
                    if (Code.OpInfo)
                    {
                        Context->Reg[REG_RSP] += *(PULONG)&Codes[i + 1];
                        i += 3;
                    }
                    else
                    {
                        Context->Reg[REG_RSP] += Codes[i + 1].FrameOffset * 8;
                        i += 2;
                    }
                    break;

                case UWOP_ALLOC_SMALL:
                    Context->Reg[REG_RSP] += (Code.OpInfo + 1) * 8;
                    i++;
                    break;

                case UWOP_SET_FPREG:
                    Context->Reg[REG_RSP] = Context->Reg[FrameRegister] - FrameOffset * 16;
                    i++;
                    break;

                case UWOP_SAVE_NONVOL:
                    Offset = Codes[i + 1].FrameOffset * 8;
                    if (!KprofRead(&Value, Establisher + Offset, sizeof(Value)))
                        return FALSE;
                    Context->Reg[Code.OpInfo] = Value;
                    i += 2;
                    break;

                case UWOP_SAVE_NONVOL_FAR:
                    Offset = *(PULONG)&Codes[i + 1];
                    if (!KprofRead(&Value, Establisher + Offset, sizeof(Value)))
                        return FALSE;
                    Context->Reg[Code.OpInfo] = Value;
                    i += 3;
                    break;

                case UWOP_PUSH_MACHFRAME:
                    /* An interrupt or exception entry: the interrupted
                     * context is in the machine frame */
                    Context->Reg[REG_RSP] += Code.OpInfo * sizeof(ULONG64);
                    *MachineFrame = Context->Reg[REG_RSP];
                    if (!KprofRead(&Context->Rip, Context->Reg[REG_RSP], sizeof(ULONG64)) ||
                        !KprofRead(&Value, Context->Reg[REG_RSP] + 0x18, sizeof(ULONG64)))
                    {
                        return FALSE;
                    }
                    Context->Reg[REG_RSP] = Value;
                    return TRUE;

                default:
                    /* XMM saves, epilog descriptions: nothing for us */
                    i += KprofUnwindOpSlots(Code);
                    break;
            }
        }

        if (!(Flags & UNW_FLAG_CHAININFO))
            break;

        /* Continue with the chained entry */
        Function = *(PRUNTIME_FUNCTION)&Codes[(Count + 1) & ~1];
        Chained = TRUE;
    }

    /* Return address */
    if (!KprofRead(&Context->Rip, Context->Reg[REG_RSP], sizeof(ULONG64)))
        return FALSE;
    Context->Reg[REG_RSP] += sizeof(ULONG64);
    return TRUE;
}

static
VOID
KprofContextFromTrapFrame(
    _Out_ PKPROF_CONTEXT Context,
    _In_ PKTRAP_FRAME TrapFrame)
{
    RtlZeroMemory(Context, sizeof(*Context));
    Context->Rip = TrapFrame->Rip;
    Context->Reg[0] = TrapFrame->Rax;
    Context->Reg[1] = TrapFrame->Rcx;
    Context->Reg[2] = TrapFrame->Rdx;
    Context->Reg[3] = TrapFrame->Rbx;
    Context->Reg[REG_RSP] = TrapFrame->Rsp;
    Context->Reg[REG_RBP] = TrapFrame->Rbp;
    Context->Reg[6] = TrapFrame->Rsi;
    Context->Reg[7] = TrapFrame->Rdi;
    Context->Reg[8] = TrapFrame->R8;
    Context->Reg[9] = TrapFrame->R9;
    Context->Reg[10] = TrapFrame->R10;
    Context->Reg[11] = TrapFrame->R11;
}

/* Walk a stack. Frames[0] is the program counter of Context. */
static
ULONG
KprofWalkStack(
    _In_ HANDLE ProcessId,
    _Inout_ PKPROF_CONTEXT Context,
    _In_ BOOLEAN KernelMode,
    _Out_writes_(MaxFrames) PULONG64 Frames,
    _In_ ULONG MaxFrames,
    _Out_ PULONG64 UserTrapFrame,
    _Out_ PBOOLEAN Truncated)
{
    ULONG Count = 0;
    ULONG64 OldRsp, MachineFrame;

    *UserTrapFrame = 0;
    *Truncated = FALSE;

    while (Count < MaxFrames)
    {
        Frames[Count++] = Context->Rip;
        OldRsp = Context->Reg[REG_RSP];

        if (!KprofVirtualUnwind(ProcessId, Context, &MachineFrame))
        {
            *Truncated = TRUE;
            break;
        }

        /* Leaving the kernel through a trap frame: the rest is user mode */
        if (KernelMode && (Context->Rip < (ULONG64)MmSystemRangeStart))
        {
            if (MachineFrame)
                *UserTrapFrame = MachineFrame - FIELD_OFFSET(KTRAP_FRAME, Rip);
            break;
        }

        /* Ran off the stack, or into the other mode */
        if ((Context->Rip == 0) ||
            ((Context->Rip >= (ULONG64)MmSystemRangeStart) != KernelMode) ||
            ((Context->Reg[REG_RSP] <= OldRsp) && !MachineFrame))
        {
            break;
        }
    }

    return Count;
}

#endif /* _M_AMD64 */

/* THE SAMPLE *****************************************************************/

static
BOOLEAN
KprofMatchesFilter(
    _In_ PEPROCESS Process,
    _In_ HANDLE ProcessId)
{
    PCHAR Name;
    ULONG i;

    if (KprofConfig.ProcessId && (HandleToUlong(ProcessId) != KprofConfig.ProcessId))
        return FALSE;

    if (KprofConfig.ImageName[0])
    {
        Name = (PCHAR)PsGetProcessImageFileName(Process);
        for (i = 0; i < sizeof(KprofConfig.ImageName); i++)
        {
            if (RtlUpperChar(Name[i]) != RtlUpperChar(KprofConfig.ImageName[i]))
                return FALSE;
            if (!Name[i])
                break;
        }
    }

    return TRUE;
}

static
VOID
NTAPI
KprofSampleRoutine(
    _In_ PKTRAP_FRAME TrapFrame,
    _In_ KPROFILE_SOURCE Source,
    _In_opt_ PVOID Context)
{
    PKPRCB Prcb = KeGetCurrentPrcb();
    PKTHREAD Thread = Prcb->CurrentThread;
    /* The process the thread belongs to, even while it is attached */
    PEPROCESS Process = (PEPROCESS)Thread->Process;
    HANDLE ProcessId = PsGetProcessId(Process);
    PKPROF_CPU Cpu;
    PKPROF_SAMPLE Sample;
    BOOLEAN UserMode = !!(TrapFrame->SegCs & MODE_MASK);
#ifdef _M_AMD64
    KPROF_CONTEXT Unwind;
    ULONG64 UserTrapFrame = 0;
    BOOLEAN Truncated;
    KTRAP_FRAME UserFrame;
#endif

    UNREFERENCED_PARAMETER(Source);
    UNREFERENCED_PARAMETER(Context);

    if (Prcb->Number >= KprofCpuCount)
        return;
    Cpu = &KprofCpus[Prcb->Number];

    if (!KprofMatchesFilter(Process, ProcessId))
    {
        Cpu->Filtered++;
        return;
    }
    Cpu->Samples++;

    Sample = &Cpu->Sample;
    Sample->Header.Type = KPROF_RECORD_SAMPLE;
    Sample->Cpu = (UCHAR)Prcb->Number;
    Sample->Irql = TrapFrame->PreviousIrql;
    Sample->Flags = 0;
    Sample->Reserved = 0;
    Sample->Reserved2 = 0;
    Sample->KernelFrames = 0;
    Sample->UserFrames = 0;
    Sample->ProcessId = HandleToUlong(ProcessId);
    Sample->ThreadId = HandleToUlong(PsGetThreadId((PETHREAD)Thread));
    Sample->Time = KeQueryInterruptTime();
    RtlCopyMemory(Sample->ImageName, PsGetProcessImageFileName(Process), sizeof(Sample->ImageName) - 1);
    Sample->ImageName[sizeof(Sample->ImageName) - 1] = 0;

    if (UserMode) Sample->Flags |= KPROF_SAMPLE_USER_MODE;
    if (Prcb->DpcRoutineActive) Sample->Flags |= KPROF_SAMPLE_DPC;
    if (Thread == Prcb->IdleThread) Sample->Flags |= KPROF_SAMPLE_IDLE;
#ifdef _M_AMD64
    if (!UserMode)
    {
        KprofContextFromTrapFrame(&Unwind, TrapFrame);
        Sample->KernelFrames = (USHORT)KprofWalkStack(NULL, &Unwind, TRUE, Sample->Frames,
                                                      KprofConfig.MaxKernelFrames,
                                                      &UserTrapFrame, &Truncated);
        if (Truncated)
        {
            Sample->Flags |= KPROF_SAMPLE_KERNEL_TRUNCATED;
            Cpu->KernelStops++;
        }
    }

    /*
     * The user mode stack, when the thread runs in its own process. If the
     * kernel stack did not lead to it, take the trap frame of the last
     * system call, but only when no interrupt or DPC runs on top of it.
     */
    if (KprofConfig.MaxUserFrames && (Thread->ApcState.Process == Thread->Process) &&
        (Process != PsInitialSystemProcess))
    {
        if (UserMode)
        {
            KprofContextFromTrapFrame(&Unwind, TrapFrame);
        }
        else if (UserTrapFrame && KprofRead(&UserFrame, (ULONG_PTR)UserTrapFrame, sizeof(UserFrame)) &&
                 (UserFrame.SegCs & MODE_MASK))
        {
            KprofContextFromTrapFrame(&Unwind, &UserFrame);
        }
        else if ((TrapFrame->PreviousIrql <= APC_LEVEL) && Thread->TrapFrame &&
                 KprofRead(&UserFrame, (ULONG_PTR)Thread->TrapFrame, sizeof(UserFrame)) &&
                 (UserFrame.SegCs & MODE_MASK))
        {
            KprofContextFromTrapFrame(&Unwind, &UserFrame);
            Sample->Flags |= KPROF_SAMPLE_USER_FROM_THREAD;
        }
        else
        {
            Unwind.Rip = 0;
        }

        if (Unwind.Rip)
        {
            Sample->UserFrames = (USHORT)KprofWalkStack(ProcessId, &Unwind, FALSE,
                                                        &Sample->Frames[Sample->KernelFrames],
                                                        KprofConfig.MaxUserFrames,
                                                        &UserTrapFrame, &Truncated);
            if (Truncated)
            {
                Sample->Flags |= KPROF_SAMPLE_USER_TRUNCATED;
                Cpu->UserStops++;
            }
        }
    }
#endif

    Sample->Header.Size = (USHORT)(FIELD_OFFSET(KPROF_SAMPLE, Frames) +
                                   (Sample->KernelFrames + Sample->UserFrames) * sizeof(ULONGLONG));
    KprofWriteRecord(Cpu, &Sample->Header);
}

/* CONTROL ********************************************************************/

static
VOID
KprofFreeBuffers(VOID)
{
    ULONG i;

    if (KprofCpus)
    {
        for (i = 0; i < KprofCpuCount; i++)
        {
            if (KprofCpus[i].Buffer)
                ExFreePoolWithTag(KprofCpus[i].Buffer, TAG_KPROF);
        }
        ExFreePoolWithTag(KprofCpus, TAG_KPROF);
        KprofCpus = NULL;
    }
    KprofCpuCount = 0;
}

static
VOID
KprofStop(VOID)
{
    if (!KprofActive)
        return;

    KeStopProfileSampling();
    KprofTracking = FALSE;
    KprofActive = FALSE;
}

static
NTSTATUS
KprofStart(
    _In_ PKPROF_START Start)
{
    ULONG i, BufferSize;
    KAFFINITY Affinity;
    NTSTATUS Status;
    KIRQL OldIrql;

    if (Start->Version != KPROF_VERSION)
        return STATUS_REVISION_MISMATCH;
    if (KprofActive)
        return STATUS_DEVICE_BUSY;

    KprofConfig = *Start;
    KprofConfig.ImageName[sizeof(KprofConfig.ImageName) - 1] = 0;
    KprofConfig.MaxKernelFrames = min(max(KprofConfig.MaxKernelFrames, 1), KPROF_MAX_FRAMES);
    KprofConfig.MaxUserFrames = min(KprofConfig.MaxUserFrames, KPROF_MAX_FRAMES);
    BufferSize = KprofConfig.BufferSize ? KprofConfig.BufferSize : KPROF_DEFAULT_BUFFER;
    BufferSize = ALIGN_UP_BY(min(max(BufferSize, KPROF_MIN_BUFFER), KPROF_MAX_BUFFER), PAGE_SIZE);
    Affinity = (KAFFINITY)KprofConfig.Affinity;
    if (!Affinity)
        Affinity = KeQueryActiveProcessors();

    /* Fresh buffers and image table */
    KprofFreeBuffers();
    KprofCpuCount = KeNumberProcessors;
    KprofCpus = ExAllocatePoolZero(NonPagedPool, KprofCpuCount * sizeof(KPROF_CPU), TAG_KPROF);
    if (!KprofCpus)
    {
        KprofCpuCount = 0;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (i = 0; i < KprofCpuCount; i++)
    {
        KprofCpus[i].Size = BufferSize;
        KprofCpus[i].Buffer = ExAllocatePoolWithTag(NonPagedPool, BufferSize, TAG_KPROF);
        if (!KprofCpus[i].Buffer)
        {
            KprofFreeBuffers();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    KeAcquireSpinLock(&KprofImageLock, &OldIrql);
    KprofImageCount = 0;
    KprofProcessCount = 0;
    KeReleaseSpinLock(&KprofImageLock, OldIrql);

    /* Follow image loads from now on, then add what is loaded already */
    KprofTracking = TRUE;
    KprofAddKernelImages();
    KprofAddUserImages();

    Status = KeStartProfileSampling(KprofSampleRoutine, NULL, ProfileTime, Affinity);
    if (!NT_SUCCESS(Status))
    {
        KprofTracking = FALSE;
        return Status;
    }

    KprofActive = TRUE;
    return STATUS_SUCCESS;
}

static
VOID
KprofGetStats(
    _Out_ PKPROF_STATS Stats)
{
    ULONG i;

    RtlZeroMemory(Stats, sizeof(*Stats));
    Stats->Processors = KprofCpuCount;
    for (i = 0; i < KprofCpuCount; i++)
    {
        Stats->Samples += KprofCpus[i].Samples;
        Stats->Filtered += KprofCpus[i].Filtered;
        Stats->Dropped += KprofCpus[i].Dropped;
        Stats->KernelUnwindStops += KprofCpus[i].KernelStops;
        Stats->UserUnwindStops += KprofCpus[i].UserStops;
    }
}

static
NTSTATUS
NTAPI
KprofCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* Sampling sees every process: only for those who may profile the system */
    if ((Stack->MajorFunction == IRP_MJ_CREATE) &&
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_SYSTEM_PROFILE_PRIVILEGE), Irp->RequestorMode))
    {
        Status = STATUS_PRIVILEGE_NOT_HELD;
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
KprofCleanup(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    /* The collector went away: do not keep sampling for nobody */
    ExAcquireFastMutex(&KprofMutex);
    KprofStop();
    ExReleaseFastMutex(&KprofMutex);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
KprofDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG InputLength = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutputLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG_PTR Information = 0;
    PUCHAR Output;

    UNREFERENCED_PARAMETER(DeviceObject);

    ExAcquireFastMutex(&KprofMutex);

    switch (Stack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_KPROF_START:
            if (InputLength < sizeof(KPROF_START))
                Status = STATUS_INVALID_PARAMETER;
            else
                Status = KprofStart(Irp->AssociatedIrp.SystemBuffer);
            break;

        case IOCTL_KPROF_STOP:
            KprofStop();
            break;

        case IOCTL_KPROF_READ:
            if (!Irp->MdlAddress)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            Output = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
            if (!Output)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            if (KprofCpus)
                Information = KprofReadRecords(Output, OutputLength);
            break;

        case IOCTL_KPROF_STATS:
            if (OutputLength < sizeof(KPROF_STATS))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            KprofGetStats(Irp->AssociatedIrp.SystemBuffer);
            Information = sizeof(KPROF_STATS);
            break;

        default:
            Status = STATUS_INVALID_DEVICE_REQUEST;
            break;
    }

    ExReleaseFastMutex(&KprofMutex);

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
VOID
NTAPI
KprofUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNICODE_STRING SymbolicLink = RTL_CONSTANT_STRING(KPROF_SYMLINK_NAME);

    UNREFERENCED_PARAMETER(DriverObject);

    KprofStop();
    if (KprofNotifyRegistered)
        PsRemoveLoadImageNotifyRoutine(KprofLoadImageNotify);
    if (KprofProcessNotifyRegistered)
        PsSetCreateProcessNotifyRoutine(KprofProcessNotify, TRUE);

    KprofFreeBuffers();
    if (KprofImages) ExFreePoolWithTag(KprofImages, TAG_KPROF);
    if (KprofProcesses) ExFreePoolWithTag(KprofProcesses, TAG_KPROF);

    IoDeleteSymbolicLink(&SymbolicLink);
    IoDeleteDevice(KprofDevice);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(KPROF_DEVICE_NAME);
    UNICODE_STRING SymbolicLink = RTL_CONSTANT_STRING(KPROF_SYMLINK_NAME);
    NTSTATUS Status;

    UNREFERENCED_PARAMETER(RegistryPath);

    ExInitializeFastMutex(&KprofMutex);
    KeInitializeSpinLock(&KprofImageLock);

    KprofImages = ExAllocatePoolZero(NonPagedPool, KPROF_MAX_IMAGES * sizeof(KPROF_IMAGE_ENTRY), TAG_KPROF);
    KprofProcesses = ExAllocatePoolZero(NonPagedPool, KPROF_MAX_PROCESSES * sizeof(KPROF_PROCESS_SLOT), TAG_KPROF);
    if (!KprofImages || !KprofProcesses)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Failure;
    }

    Status = IoCreateDevice(DriverObject, 0, &DeviceName, FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN, FALSE, &KprofDevice);
    if (!NT_SUCCESS(Status))
        goto Failure;

    Status = IoCreateSymbolicLink(&SymbolicLink, &DeviceName);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(KprofDevice);
        goto Failure;
    }

    KprofNotifyRegistered = NT_SUCCESS(PsSetLoadImageNotifyRoutine(KprofLoadImageNotify));
    KprofProcessNotifyRegistered = NT_SUCCESS(PsSetCreateProcessNotifyRoutine(KprofProcessNotify, FALSE));

    DriverObject->MajorFunction[IRP_MJ_CREATE] = KprofCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = KprofCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = KprofCleanup;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = KprofDeviceControl;
    DriverObject->DriverUnload = KprofUnload;
    return STATUS_SUCCESS;

Failure:
    if (KprofImages) ExFreePoolWithTag(KprofImages, TAG_KPROF);
    if (KprofProcesses) ExFreePoolWithTag(KprofProcesses, TAG_KPROF);
    KprofImages = NULL;
    KprofProcesses = NULL;
    return Status;
}
