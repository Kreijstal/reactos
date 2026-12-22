/*
 * PROJECT:         ReactOS NT Library
 * FILE:            dll/ntdll/chpe.c
 * PURPOSE:         CHPE (ARM64EC) emulator integration for x64-on-ARM64
 *
 * CHPE (Compiled Hybrid Portable Executable) allows running x86_64 (AMD64)
 * binaries on an ARM64 host by loading the FEX ARM64EC emulator DLL and
 * calling its process/thread init, exception translation, and memory
 * notification hooks.
 */

#include <ntdll.h>

#define NDEBUG
#include <debug.h>

#if defined(_M_ARM64)

/* Function pointer types for the arm64ecfex.dll exports */
typedef NTSTATUS (NTAPI *PCHPE_PROCESS_INIT)(VOID);
typedef VOID     (NTAPI *PCHPE_PROCESS_TERM)(HANDLE, BOOLEAN, NTSTATUS);
typedef NTSTATUS (NTAPI *PCHPE_THREAD_INIT)(VOID);
typedef NTSTATUS (NTAPI *PCHPE_THREAD_TERM)(HANDLE, LONG);
typedef NTSTATUS (NTAPI *PCHPE_RESET_TO_CONSISTENT_STATE)(PEXCEPTION_RECORD, PCONTEXT, PVOID /* ARM64_NT_CONTEXT * */);

typedef VOID     (NTAPI *PCHPE_NOTIFY_MEMORY_ALLOC)(PVOID, SIZE_T, ULONG, ULONG, BOOLEAN, NTSTATUS);
typedef VOID     (NTAPI *PCHPE_NOTIFY_MEMORY_FREE)(PVOID, SIZE_T, ULONG, BOOLEAN, NTSTATUS);
typedef VOID     (NTAPI *PCHPE_NOTIFY_MEMORY_PROTECT)(PVOID, SIZE_T, ULONG, BOOLEAN, NTSTATUS);
typedef NTSTATUS (NTAPI *PCHPE_NOTIFY_MAP_VIEW)(PVOID, PVOID, PVOID, SIZE_T, ULONG, ULONG);
typedef VOID     (NTAPI *PCHPE_NOTIFY_UNMAP_VIEW)(PVOID, BOOLEAN, NTSTATUS);
typedef VOID     (NTAPI *PCHPE_FLUSH_ICACHE_HEAVY)(const void *, SIZE_T);
typedef VOID     (NTAPI *PCHPE_FLUSH_ICACHE)(const void *, SIZE_T);
typedef VOID     (NTAPI *PCHPE_NOTIFY_MEMORY_DIRTY)(void *, SIZE_T);
typedef VOID     (NTAPI *PCHPE_NOTIFY_READ_FILE)(HANDLE, void *, SIZE_T, BOOLEAN, NTSTATUS);
typedef BOOLEAN  (WINAPI *PCHPE_IS_PROCESSOR_FEATURE_PRESENT)(UINT);
typedef VOID     (NTAPI *PCHPE_UPDATE_PROCESSOR_INFO)(PVOID);

typedef struct _CHPE_V2_CPU_AREA_INFO
{
    BOOLEAN InSimulation;
    BOOLEAN InSyscallCallback;
    UCHAR Reserved0[6];
    ULONG64 EmulatorStackBase;
    ULONG64 EmulatorStackLimit;
    PVOID ContextAmd64;
    PULONG SuspendDoorbell;
    ULONG64 LoadingModuleModflag;
    PVOID EmulatorData[4];
    ULONG64 EmulatorDataInline;
} CHPE_V2_CPU_AREA_INFO, *PCHPE_V2_CPU_AREA_INFO;

typedef struct _IMAGE_ARM64EC_METADATA
{
    ULONG Version;
    ULONG CodeMap;
    ULONG CodeMapCount;
    ULONG CodeRangesToEntryPoints;
    ULONG RedirectionMetadata;
    ULONG DispatchCallNoRedirect;
    ULONG DispatchRet;
    ULONG DispatchCall;
    ULONG DispatchIcall;
    ULONG DispatchIcallCfg;
    ULONG AlternateEntryPoint;
    ULONG AuxiliaryIat;
    ULONG CodeRangesToEntryPointsCount;
    ULONG RedirectionMetadataCount;
    ULONG GetX64InformationFunctionPointer;
    ULONG SetX64InformationFunctionPointer;
    ULONG ExtraRfeTable;
    ULONG ExtraRfeTableSize;
    ULONG DispatchFptr;
    ULONG AuxiliaryIatCopy;
    ULONG Helper[9];
} IMAGE_ARM64EC_METADATA, *PIMAGE_ARM64EC_METADATA;

typedef struct _IMAGE_ARM64EC_REDIRECTION_ENTRY
{
    ULONG Source;
    ULONG Destination;
} IMAGE_ARM64EC_REDIRECTION_ENTRY, *PIMAGE_ARM64EC_REDIRECTION_ENTRY;

typedef struct _IMAGE_CHPE_RANGE_ENTRY
{
    union
    {
        ULONG StartOffset;
        struct
        {
            ULONG NativeCode : 1;
            ULONG AddressBits : 31;
        } DUMMYSTRUCTNAME;
    } DUMMYUNIONNAME;
    ULONG Length;
} IMAGE_CHPE_RANGE_ENTRY, *PIMAGE_CHPE_RANGE_ENTRY;

#define CHPE_TEB_CPU_AREA_OFFSET 0x1788
#ifdef ENABLE_FEX_ARM64EC
C_ASSERT(FIELD_OFFSET(TEB, DeallocationBStore) == CHPE_TEB_CPU_AREA_OFFSET);
#endif
#define CHPE_CONTEXT_AMD64_SIZE  0x1000
#define CHPE_PEB_EC_CODE_BITMAP_OFFSET 0x368
#define CHPE_BITMAP_INITIAL_COMMIT 0x100000
#ifdef ENABLE_FEX_ARM64EC
/* FEX Module.S indexes one bit per 4 KiB page in the 47-bit user VA.
 * Keep a second bit per *bitmap page* for fault-free RtlIsEcCode reads. */
#define CHPE_EC_CODE_BITMAP_SIZE (1ULL << 32)
#define CHPE_BITMAP_PAGE_SHIFT (PAGE_SHIFT + 3)
C_ASSERT(PAGE_SHIFT == 12);
C_ASSERT(CHPE_EC_CODE_BITMAP_SIZE * 8ULL * PAGE_SIZE == (1ULL << 47));
static volatile LONG64 ChpeCommitted[CHPE_EC_CODE_BITMAP_SIZE / PAGE_SIZE / 64];
#else
#define CHPE_EC_CODE_BITMAP_SIZE CHPE_BITMAP_INITIAL_COMMIT
#endif

/* Exported entry/dispatch trampolines (DATA exports, resolved at load time) */
typedef struct _CHPE_DISPATCH_TABLE
{
    PVOID DispatchJump;
    PVOID RetToEntryThunk;
    PVOID ExitToX64;
    PVOID BeginSimulation;
} CHPE_DISPATCH_TABLE, *PCHPE_DISPATCH_TABLE;

/* CHPE emulator state, stored in ntdll globals (per-process) */
static HMODULE ChpeEmulatorModule;
static PCHPE_PROCESS_INIT              pChpeProcessInit;
static PCHPE_PROCESS_TERM              pChpeProcessTerm;
static PCHPE_THREAD_INIT               pChpeThreadInit;
static PCHPE_THREAD_TERM               pChpeThreadTerm;
static PCHPE_RESET_TO_CONSISTENT_STATE pChpeResetToConsistentState;
static PCHPE_NOTIFY_MEMORY_ALLOC       pChpeNotifyMemoryAlloc;
static PCHPE_NOTIFY_MEMORY_FREE        pChpeNotifyMemoryFree;
static PCHPE_NOTIFY_MEMORY_PROTECT     pChpeNotifyMemoryProtect;
static PCHPE_NOTIFY_MAP_VIEW           pChpeNotifyMapViewOfSection;
static PCHPE_NOTIFY_UNMAP_VIEW         pChpeNotifyUnmapViewOfSection;
static PCHPE_FLUSH_ICACHE_HEAVY        pChpeFlushInstructionCacheHeavy;
static PCHPE_FLUSH_ICACHE              pChpeFlushInstructionCache;
static PCHPE_NOTIFY_MEMORY_DIRTY       pChpeNotifyMemoryDirty;
static PCHPE_NOTIFY_READ_FILE          pChpeNotifyReadFile;
static PCHPE_IS_PROCESSOR_FEATURE_PRESENT pChpeIsProcessorFeaturePresent;
static PCHPE_UPDATE_PROCESSOR_INFO     pChpeUpdateProcessorInfo;
static CHPE_DISPATCH_TABLE             ChpeDispatchTable;

/* Whether the CHPE emulator has been loaded for this process */
static BOOLEAN ChpeEmulatorLoaded = FALSE;
static PVOID ChpeEcCodeBitmap;
#ifdef ENABLE_FEX_ARM64EC
static NTSTATUS ChpepCreateWorkQueue(VOID);
static VOID ChpepDestroyWorkQueue(VOID);
#endif

static const UNICODE_STRING ChpeDllName = RTL_CONSTANT_STRING(L"arm64ecfex.dll");

static
PCHPE_V2_CPU_AREA_INFO *
ChpepGetTebCpuAreaSlot(VOID)
{
    return (PCHPE_V2_CPU_AREA_INFO *)((PBYTE)NtCurrentTeb() +
                                      CHPE_TEB_CPU_AREA_OFFSET);
}

static
PCHPE_V2_CPU_AREA_INFO
ChpepGetCurrentCpuArea(VOID)
{
    return *ChpepGetTebCpuAreaSlot();
}

static
BOOLEAN
ChpepIsCurrentThreadInitialized(VOID)
{
    PCHPE_V2_CPU_AREA_INFO CpuArea = ChpepGetCurrentCpuArea();

    return CpuArea && CpuArea->EmulatorData[1];
}

static
PVOID *
ChpepGetPebEcCodeBitmapSlot(VOID)
{
    return (PVOID *)((PBYTE)NtCurrentPeb() + CHPE_PEB_EC_CODE_BITMAP_OFFSET);
}

static
NTSTATUS
ChpepEnsureProcessData(VOID)
{
    PVOID *EcCodeBitmapSlot = ChpepGetPebEcCodeBitmapSlot();
    PVOID EcCodeBitmap = NULL;
    SIZE_T RegionSize = CHPE_EC_CODE_BITMAP_SIZE;
    NTSTATUS Status;

    if (ChpeEcCodeBitmap)
    {
        *EcCodeBitmapSlot = ChpeEcCodeBitmap;
        return STATUS_SUCCESS;
    }

#ifdef ENABLE_FEX_ARM64EC
    /* Reserve the entire span before exposing it at PEB+0x368. FEX's
     * overcommit handler also uses this exact span for dynamic code. */
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &EcCodeBitmap, 0,
                                     &RegionSize, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

    RegionSize = CHPE_BITMAP_INITIAL_COMMIT;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &EcCodeBitmap, 0,
                                     &RegionSize, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
    {
        RegionSize = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &EcCodeBitmap, &RegionSize, MEM_RELEASE);
        return Status;
    }
    RtlFillMemory((PVOID)ChpeCommitted, CHPE_BITMAP_INITIAL_COMMIT / PAGE_SIZE / 8, 0xff);
#else
    Status = NtAllocateVirtualMemory(NtCurrentProcess(),
                                     &EcCodeBitmap,
                                     0,
                                     &RegionSize,
                                     MEM_RESERVE | MEM_COMMIT,
                                     PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

#endif
    ChpeEcCodeBitmap = EcCodeBitmap;
    *EcCodeBitmapSlot = ChpeEcCodeBitmap;
    return STATUS_SUCCESS;
}

static
VOID
ChpepFreeProcessData(VOID)
{
    PVOID *EcCodeBitmapSlot = ChpepGetPebEcCodeBitmapSlot();

#ifdef ENABLE_FEX_ARM64EC
    ChpepDestroyWorkQueue();
#endif
    if (*EcCodeBitmapSlot == ChpeEcCodeBitmap)
        *EcCodeBitmapSlot = NULL;

    if (ChpeEcCodeBitmap)
    {
        PVOID BaseAddress = ChpeEcCodeBitmap;
        SIZE_T RegionSize = 0;

        NtFreeVirtualMemory(NtCurrentProcess(),
                            &BaseAddress,
                            &RegionSize,
                            MEM_RELEASE);
        ChpeEcCodeBitmap = NULL;
#ifdef ENABLE_FEX_ARM64EC
        RtlZeroMemory((PVOID)ChpeCommitted, sizeof(ChpeCommitted));
#endif
    }
}

static
PIMAGE_ARM64EC_METADATA
ChpepGetArm64EcMetadata(PVOID ImageBase)
{
    PIMAGE_NT_HEADERS NtHeader;
    PVOID LoadConfig;
    ULONG ConfigSize, SizeOfImage;
    ULONG_PTR ImageStart, ImageEnd, Candidate;
    PIMAGE_ARM64EC_METADATA Metadata;

    if (!ImageBase)
        return NULL;

    NtHeader = RtlImageNtHeader(ImageBase);
    if (!NtHeader ||
        NtHeader->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
    {
        return NULL;
    }

    SizeOfImage = NtHeader->OptionalHeader.SizeOfImage;
    ImageStart = (ULONG_PTR)ImageBase;
    ImageEnd = ImageStart + SizeOfImage;
    if (SizeOfImage < sizeof(*Metadata) || ImageEnd < ImageStart)
        return NULL;

    LoadConfig = RtlImageDirectoryEntryToData(ImageBase,
                                              TRUE,
                                              IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG,
                                              &ConfigSize);
    /* IMAGE_LOAD_CONFIG_DIRECTORY64.CHPEMetadataPointer is at 0xc8 in
     * the LLVM-MinGW SDK. This tree's load config ends before that field. */
    if (!LoadConfig || ConfigSize < 0xc8 + sizeof(ULONG_PTR) ||
        (ULONG_PTR)LoadConfig < ImageStart || (ULONG_PTR)LoadConfig > ImageEnd ||
        ConfigSize > ImageEnd - (ULONG_PTR)LoadConfig)
        return NULL;

    Candidate = *(UNALIGNED ULONG_PTR *)((PBYTE)LoadConfig + 0xc8);
    if (Candidate < ImageStart || Candidate > ImageEnd - sizeof(*Metadata))
        return NULL;
    Metadata = (PIMAGE_ARM64EC_METADATA)Candidate;
    if (Metadata->Version != 1 || !Metadata->CodeMap || !Metadata->CodeMapCount ||
        Metadata->CodeMap >= SizeOfImage ||
        Metadata->CodeMapCount >
        (SizeOfImage - Metadata->CodeMap) / sizeof(IMAGE_CHPE_RANGE_ENTRY))
        return NULL;
    return Metadata;
}

#ifdef ENABLE_FEX_ARM64EC
static BOOLEAN
ChpepIsBitmapPageCommitted(ULONG_PTR Index)
{
    return (ChpeCommitted[Index / 64] & (1ULL << (Index % 64))) != 0;
}

/* Called under the loader lock, including for x64-only images. DispatchJump
 * checks a target directly even when all of its EC bits are zero. */
static NTSTATUS
ChpepCommitImageBitmap(ULONG_PTR Address, ULONG Size)
{
    ULONG_PTR Index, Last;
    NTSTATUS Status;
    if (!Size || Address > (ULONG_PTR)MI_HIGHEST_USER_ADDRESS ||
        Size - 1 > (ULONG_PTR)MI_HIGHEST_USER_ADDRESS - Address)
        return STATUS_INVALID_IMAGE_FORMAT;

    Index = (Address >> PAGE_SHIFT) >> CHPE_BITMAP_PAGE_SHIFT;
    Last = ((Address + Size - 1) >> PAGE_SHIFT) >> CHPE_BITMAP_PAGE_SHIFT;
    for (; Index <= Last; ++Index)
    {
        PVOID Base = (PBYTE)ChpeEcCodeBitmap + (Index << PAGE_SHIFT);
        SIZE_T Bytes = PAGE_SIZE;
        if (ChpepIsBitmapPageCommitted(Index))
            continue;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Bytes,
                                         MEM_COMMIT, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
        InterlockedOr64(&ChpeCommitted[Index / 64], (LONG64)(1ULL << (Index % 64)));
    }
    return STATUS_SUCCESS;
}
#endif

static VOID
ChpepUpdateCodeRange(ULONG_PTR Address, ULONG Length, BOOLEAN Mark)
{
    ULONG_PTR Page, EndPage;
    volatile LONG64 *Bitmap = ChpeEcCodeBitmap;
    if (!Bitmap || !Length || Address > (ULONG_PTR)MI_HIGHEST_USER_ADDRESS ||
        Length - 1 > (ULONG_PTR)MI_HIGHEST_USER_ADDRESS - Address)
        return;

    Page = Address >> PAGE_SHIFT;
    EndPage = (Address + Length - 1) >> PAGE_SHIFT;
    for (; Page <= EndPage && Page < CHPE_EC_CODE_BITMAP_SIZE * 8ULL; ++Page)
    {
        LONG64 Mask = (LONG64)(1ULL << (Page % 64));
#ifdef ENABLE_FEX_ARM64EC
        if (!ChpepIsBitmapPageCommitted(Page >> CHPE_BITMAP_PAGE_SHIFT))
            continue;
#endif
        if (Mark)
            InterlockedOr64(&Bitmap[Page / 64], Mask);
        else
            InterlockedAnd64(&Bitmap[Page / 64], ~Mask);
    }
}

#ifdef ENABLE_FEX_ARM64EC
/* The FEX Windows allocator owns these dynamic code ranges. They do
 * not appear on the list of loaded PE images. */
NTSTATUS NTAPI
RtlWow64SetEcCodeRange(PVOID Base, SIZE_T Size, BOOLEAN Mark)
{
    NTSTATUS Status;
    if (!ChpeEcCodeBitmap || !Base || !Size || Size > MAXULONG)
        return STATUS_INVALID_PARAMETER;
    if (Mark)
    {
        Status = ChpepCommitImageBitmap((ULONG_PTR)Base, (ULONG)Size);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    ChpepUpdateCodeRange((ULONG_PTR)Base, (ULONG)Size, Mark);
    return STATUS_SUCCESS;
}

VOID NTAPI
ChpeUnregisterImage(PVOID Base, ULONG Size)
{
    ChpepUpdateCodeRange((ULONG_PTR)Base, Size, FALSE);
}
#endif

static
VOID
ChpepWritePointer(PVOID Address,
                  PVOID Value)
{
    PVOID ProtectBase;
    SIZE_T ProtectSize;
    ULONG OldProtect, IgnoredProtect;
    NTSTATUS Status;

    ProtectBase = Address;
    ProtectSize = sizeof(PVOID);
    Status = NtProtectVirtualMemory(NtCurrentProcess(),
                                    &ProtectBase,
                                    &ProtectSize,
                                    PAGE_READWRITE,
                                    &OldProtect);
    if (!NT_SUCCESS(Status))
        return;

    *(PVOID *)Address = Value;

    ProtectBase = Address;
    ProtectSize = sizeof(PVOID);
    NtProtectVirtualMemory(NtCurrentProcess(),
                           &ProtectBase,
                           &ProtectSize,
                           OldProtect,
                           &IgnoredProtect);
}

static
VOID
__attribute__((naked))
ChpepArm64EcNoopCheck(VOID)
{
    __asm__ volatile("ret");
}

static
VOID
ChpepPatchArm64EcDispatchHelpers(PVOID ImageBase,
                                 ULONG SizeOfImage,
                                 PIMAGE_ARM64EC_METADATA Metadata)
{
    if (Metadata->DispatchCall &&
        Metadata->DispatchCall <= SizeOfImage - sizeof(PVOID))
    {
        ChpepWritePointer((PBYTE)ImageBase + Metadata->DispatchCall,
                          ChpepArm64EcNoopCheck);
    }

    if (Metadata->DispatchIcall &&
        Metadata->DispatchIcall <= SizeOfImage - sizeof(PVOID))
    {
        ChpepWritePointer((PBYTE)ImageBase + Metadata->DispatchIcall,
                          ChpepArm64EcNoopCheck);
    }

    if (Metadata->DispatchIcallCfg &&
        Metadata->DispatchIcallCfg <= SizeOfImage - sizeof(PVOID))
    {
        ChpepWritePointer((PBYTE)ImageBase + Metadata->DispatchIcallCfg,
                          ChpepArm64EcNoopCheck);
    }
}

BOOLEAN
NTAPI
ChpeRegisterArm64EcImage(PVOID ImageBase)
{
    PIMAGE_ARM64EC_METADATA Metadata;
    PIMAGE_CHPE_RANGE_ENTRY Range;
    PIMAGE_NT_HEADERS NtHeader;
    ULONG Index;

    NtHeader = RtlImageNtHeader(ImageBase);
    if (!NtHeader || !NT_SUCCESS(ChpepEnsureProcessData()))
        return FALSE;

#ifdef ENABLE_FEX_ARM64EC
    if (!NT_SUCCESS(ChpepCommitImageBitmap((ULONG_PTR)ImageBase, NtHeader->OptionalHeader.SizeOfImage)))
        return FALSE;
#endif
    Metadata = ChpepGetArm64EcMetadata(ImageBase);
    if (!Metadata)
        return TRUE; /* Pure x64, no native ranges. */

    Range = (PIMAGE_CHPE_RANGE_ENTRY)((PBYTE)ImageBase + Metadata->CodeMap);
    for (Index = 0; Index < Metadata->CodeMapCount; ++Index)
    {
        ULONG Start = Range[Index].StartOffset & ~3UL;
        if (Start >= NtHeader->OptionalHeader.SizeOfImage ||
            Range[Index].Length > NtHeader->OptionalHeader.SizeOfImage - Start)
            return FALSE;
    }

    ChpepPatchArm64EcDispatchHelpers(ImageBase,
                                     NtHeader->OptionalHeader.SizeOfImage,
                                     Metadata);
    for (Index = 0; Index < Metadata->CodeMapCount; ++Index)
    {
        if (Range[Index].StartOffset & 1)
            ChpepUpdateCodeRange((ULONG_PTR)ImageBase + (Range[Index].StartOffset & ~3UL),
                                 Range[Index].Length, TRUE);
    }

    return TRUE;
}

static
VOID
ChpepFreeCurrentCpuArea(VOID)
{
    PCHPE_V2_CPU_AREA_INFO *Slot = ChpepGetTebCpuAreaSlot();
    PCHPE_V2_CPU_AREA_INFO CpuArea = *Slot;

    if (!CpuArea)
        return;

    if (CpuArea->ContextAmd64)
        RtlFreeHeap(RtlGetProcessHeap(), 0, CpuArea->ContextAmd64);

    RtlFreeHeap(RtlGetProcessHeap(), 0, CpuArea);
    *Slot = NULL;
}

static
NTSTATUS
ChpepEnsureCurrentCpuArea(VOID)
{
    PCHPE_V2_CPU_AREA_INFO *Slot = ChpepGetTebCpuAreaSlot();
    PCHPE_V2_CPU_AREA_INFO CpuArea;

    if (*Slot)
        return STATUS_SUCCESS;

    CpuArea = RtlAllocateHeap(RtlGetProcessHeap(),
                              HEAP_ZERO_MEMORY,
                              sizeof(*CpuArea));
    if (!CpuArea)
        return STATUS_NO_MEMORY;

    CpuArea->ContextAmd64 = RtlAllocateHeap(RtlGetProcessHeap(),
                                            HEAP_ZERO_MEMORY,
                                            CHPE_CONTEXT_AMD64_SIZE);
    if (!CpuArea->ContextAmd64)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, CpuArea);
        return STATUS_NO_MEMORY;
    }

    *Slot = CpuArea;
    return STATUS_SUCCESS;
}

static
ULONG_PTR
ChpepCallX64Routine(PVOID EntryPoint,
                    ULONG_PTR Arg0,
                    ULONG_PTR Arg1,
                    ULONG_PTR Arg2,
                    ULONG_PTR Arg3)
{
    ULONG_PTR Result;

    if (!ChpeEmulatorLoaded || !ChpeDispatchTable.ExitToX64)
        return 0;

    __asm__ volatile(
        "mov x0, %x[arg0]\n"
        "mov x1, %x[arg1]\n"
        "mov x2, %x[arg2]\n"
        "mov x3, %x[arg3]\n"
        "mov x9, %x[target]\n"
        "sub sp, sp, #0x20\n"
        "blr %x[dispatch]\n"
        "add sp, sp, #0x20\n"
        "mov %x[result], x0\n"
        : [result] "=r" (Result)
        : [arg0] "r" (Arg0),
          [arg1] "r" (Arg1),
          [arg2] "r" (Arg2),
          [arg3] "r" (Arg3),
          [target] "r" (EntryPoint),
          [dispatch] "r" (ChpeDispatchTable.ExitToX64)
        : "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7",
          "x8", "x9", "x10", "x11", "x12", "x13", "x14",
          "x15", "x16", "x17", "x30", "memory");

    return Result;
}

/* An ARM64EC export can point at an x64 entry thunk. Resolve the
 * corresponding native function before the emulator is running. */
static NTSTATUS
ChpepGetNativeExport(PVOID Image, PANSI_STRING Name, PVOID *Function)
{
    ULONG_PTR Native;
    NTSTATUS Status = LdrGetProcedureAddress(Image, Name, 0, Function);
    if (NT_SUCCESS(Status) &&
        ChpeGetArm64EcRedirection(Image, (ULONG_PTR)*Function - (ULONG_PTR)Image, &Native))
        *Function = (PBYTE)Image + Native;
    return Status;
}

static
NTSTATUS
ChpepLoadEmulator(VOID)
{
    ANSI_STRING ProcInitName = RTL_CONSTANT_STRING("ProcessInit");
    ANSI_STRING ProcTermName = RTL_CONSTANT_STRING("ProcessTerm");
    ANSI_STRING ThreadInitName = RTL_CONSTANT_STRING("ThreadInit");
    ANSI_STRING ThreadTermName = RTL_CONSTANT_STRING("ThreadTerm");
    ANSI_STRING ResetName = RTL_CONSTANT_STRING("ResetToConsistentState");
    ANSI_STRING NotifyAllocName = RTL_CONSTANT_STRING("NotifyMemoryAlloc");
    ANSI_STRING NotifyFreeName = RTL_CONSTANT_STRING("NotifyMemoryFree");
    ANSI_STRING NotifyProtectName = RTL_CONSTANT_STRING("NotifyMemoryProtect");
    ANSI_STRING NotifyMapName = RTL_CONSTANT_STRING("NotifyMapViewOfSection");
    ANSI_STRING NotifyUnmapName = RTL_CONSTANT_STRING("NotifyUnmapViewOfSection");
    ANSI_STRING FlushHeavyName = RTL_CONSTANT_STRING("FlushInstructionCacheHeavy");
    ANSI_STRING FlushName = RTL_CONSTANT_STRING("BTCpu64FlushInstructionCache");
    ANSI_STRING DirtyName = RTL_CONSTANT_STRING("BTCpu64NotifyMemoryDirty");
    ANSI_STRING ReadFileName = RTL_CONSTANT_STRING("BTCpu64NotifyReadFile");
    ANSI_STRING IsFeatureName = RTL_CONSTANT_STRING("BTCpu64IsProcessorFeaturePresent");
    ANSI_STRING UpdateProcInfoName = RTL_CONSTANT_STRING("UpdateProcessorInformation");
    ANSI_STRING DispatchJumpName = RTL_CONSTANT_STRING("DispatchJump");
    ANSI_STRING RetToEntryName = RTL_CONSTANT_STRING("RetToEntryThunk");
    ANSI_STRING ExitToX64Name = RTL_CONSTANT_STRING("ExitToX64");
    ANSI_STRING BeginSimName = RTL_CONSTANT_STRING("BeginSimulation");
    NTSTATUS Status;
    UNICODE_STRING DllName;
    PVOID Base;

    RtlInitUnicodeString(&DllName, ChpeDllName.Buffer);

    Status = LdrLoadDll(NULL, NULL, &DllName, &Base);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("CHPE: Failed to load %wZ, Status = 0x%08lx\n", &DllName, Status);
        return Status;
    }

    ChpeEmulatorModule = Base;

#define CHPE_GET_PROC(name, field) \
    Status = ChpepGetNativeExport(Base, &name##Name, (PVOID*)&field); \
    if (!NT_SUCCESS(Status)) { \
        DPRINT1("CHPE: Failed to resolve %Z, Status = 0x%08lx\n", &name##Name, Status); \
        return Status; \
    }

    CHPE_GET_PROC(ProcInit, pChpeProcessInit);
    CHPE_GET_PROC(ProcTerm, pChpeProcessTerm);
    CHPE_GET_PROC(ThreadInit, pChpeThreadInit);
    CHPE_GET_PROC(ThreadTerm, pChpeThreadTerm);
    CHPE_GET_PROC(Reset, pChpeResetToConsistentState);
    CHPE_GET_PROC(NotifyAlloc, pChpeNotifyMemoryAlloc);
    CHPE_GET_PROC(NotifyFree, pChpeNotifyMemoryFree);
    CHPE_GET_PROC(NotifyProtect, pChpeNotifyMemoryProtect);
    CHPE_GET_PROC(NotifyMap, pChpeNotifyMapViewOfSection);
    CHPE_GET_PROC(NotifyUnmap, pChpeNotifyUnmapViewOfSection);
    CHPE_GET_PROC(FlushHeavy, pChpeFlushInstructionCacheHeavy);
    CHPE_GET_PROC(Flush, pChpeFlushInstructionCache);
    CHPE_GET_PROC(Dirty, pChpeNotifyMemoryDirty);
    CHPE_GET_PROC(ReadFile, pChpeNotifyReadFile);
    CHPE_GET_PROC(IsFeature, pChpeIsProcessorFeaturePresent);
    CHPE_GET_PROC(UpdateProcInfo, pChpeUpdateProcessorInfo);

    /* Resolve DATA exports (trampoline addresses) */
    Status = LdrGetProcedureAddress(Base, &DispatchJumpName, 0, (PVOID*)&ChpeDispatchTable.DispatchJump);
    if (!NT_SUCCESS(Status)) return Status;
    Status = LdrGetProcedureAddress(Base, &RetToEntryName, 0, (PVOID*)&ChpeDispatchTable.RetToEntryThunk);
    if (!NT_SUCCESS(Status)) return Status;
    Status = LdrGetProcedureAddress(Base, &ExitToX64Name, 0, (PVOID*)&ChpeDispatchTable.ExitToX64);
    if (!NT_SUCCESS(Status)) return Status;
    Status = LdrGetProcedureAddress(Base, &BeginSimName, 0, (PVOID*)&ChpeDispatchTable.BeginSimulation);
    if (!NT_SUCCESS(Status)) return Status;

#undef CHPE_GET_PROC

    return STATUS_SUCCESS;
}

/*
 * Called by LdrpInitializeProcess for the first thread of a CHPE process.
 * Returns STATUS_SUCCESS on success, or an error if the emulator could
 * not be loaded or initialized.
 */
NTSTATUS
NTAPI
ChpeInitializeProcess(VOID)
{
    NTSTATUS Status;

    if (ChpeEmulatorLoaded)
        return STATUS_SUCCESS;

#ifdef ENABLE_FEX_ARM64EC
    /* FEX dispatches native NTDLL targets through its ARM64 return
     * bridge. Mark the module before the first translated import call. */
    extern PLDR_DATA_TABLE_ENTRY LdrpNtDllDataTableEntry;
    if (!ChpeRegisterArm64EcImage(NtCurrentPeb()->ImageBaseAddress) ||
        !LdrpNtDllDataTableEntry ||
        !NT_SUCCESS(RtlWow64SetEcCodeRange(LdrpNtDllDataTableEntry->DllBase,
                                           LdrpNtDllDataTableEntry->SizeOfImage, TRUE)))
    {
        ChpepFreeProcessData();
        return STATUS_INVALID_IMAGE_FORMAT;
    }
#endif
    Status = ChpepLoadEmulator();
    if (!NT_SUCCESS(Status))
    {
        ChpepFreeProcessData();
        return Status;
    }

    Status = ChpepEnsureProcessData();
    if (!NT_SUCCESS(Status))
        return Status;

#ifdef ENABLE_FEX_ARM64EC
    Status = ChpepCreateWorkQueue();
    if (!NT_SUCCESS(Status))
    {
        ChpepFreeProcessData();
        return Status;
    }
#endif
    Status = pChpeProcessInit();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("[CHPE] ntdll: ProcessInit failed, Status = 0x%08lx\n", Status);
        ChpepFreeProcessData();
        return Status;
    }

    ChpeEmulatorLoaded = TRUE;
    return STATUS_SUCCESS;
}

/*
 * Called by LdrpInitializeThread for each thread in a CHPE process.
 */
NTSTATUS
NTAPI
ChpeInitializeThread(VOID)
{
    NTSTATUS Status;

    if (!ChpeEmulatorLoaded)
        return STATUS_UNSUCCESSFUL;

    if (ChpepIsCurrentThreadInitialized())
        return STATUS_SUCCESS;

    Status = ChpepEnsureCurrentCpuArea();
    if (!NT_SUCCESS(Status))
        return Status;

    Status = pChpeThreadInit();
    if (!NT_SUCCESS(Status))
        ChpepFreeCurrentCpuArea();

    return Status;
}

/*
 * Called when a CHPE thread terminates.
 */
VOID
NTAPI
ChpeCleanupThread(HANDLE ThreadHandle, LONG ExitCode)
{
    if (!ChpeEmulatorLoaded)
        return;

    if (!ChpepIsCurrentThreadInitialized())
        return;

    pChpeThreadTerm(ThreadHandle, ExitCode);
    ChpepFreeCurrentCpuArea();
}

/*
 * Called during process teardown.
 */
VOID
NTAPI
ChpeCleanupProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus)
{
    if (!ChpeEmulatorLoaded)
        return;

    pChpeProcessTerm(ProcessHandle, TRUE, ExitStatus);
    ChpepFreeProcessData();
    ChpeEmulatorLoaded = FALSE;
}

/*
 * Determine if the current process is a CHPE (x64-on-ARM64) process by
 * checking the PE header machine type of the main executable.
 *
 * Returns TRUE if the process image is IMAGE_FILE_MACHINE_AMD64
 * running on an ARM64 host.
 */
BOOLEAN
NTAPI
ChpeIsChpeProcess(VOID)
{
    PPEB Peb = NtCurrentPeb();
    PIMAGE_NT_HEADERS NtHeader;

    if (Peb == NULL || Peb->ImageBaseAddress == NULL)
        return FALSE;

    NtHeader = RtlImageNtHeader(Peb->ImageBaseAddress);
    if (NtHeader == NULL)
        return FALSE;

    return (NtHeader->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64);
}

/*
 * Check whether the CHPE emulator has been loaded and ProcessInit called.
 */
BOOLEAN
NTAPI
ChpeIsEmulatorReady(VOID)
{
    return ChpeEmulatorLoaded;
}

/*
 * Forward an ARM64 exception to the CHPE emulator for translation to x64.
 * Called by KiUserExceptionDispatcher before RtlDispatchException.
 *
 * If the emulator handles the exception internally, this call continues
 * execution through the native context and does not return.  If it returns,
 * dispatch the exception normally through the ARM64 SEH chain.
 */
BOOLEAN
NTAPI
ChpeDispatchException(PEXCEPTION_RECORD ExceptionRecord,
                      PCONTEXT Context)
{
    if (!ChpeEmulatorLoaded)
        return FALSE;

    if (!ChpepIsCurrentThreadInitialized())
        return FALSE;

    pChpeResetToConsistentState(ExceptionRecord,
                                Context,
                                Context /* Native ARM64 context */);
    return FALSE;
}

BOOLEAN
NTAPI
ChpeShouldEmulateImage(PVOID ImageBase)
{
    PIMAGE_NT_HEADERS NtHeader;

    if (!ImageBase)
        return FALSE;

    NtHeader = RtlImageNtHeader(ImageBase);
    return (NtHeader &&
            NtHeader->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64);
}

#ifdef ENABLE_FEX_ARM64EC
BOOLEAN NTAPI
ChpeIsNativeEntry(PVOID Base, ULONG_PTR Rva)
{
    PIMAGE_ARM64EC_METADATA Metadata = ChpepGetArm64EcMetadata(Base);
    PIMAGE_CHPE_RANGE_ENTRY Map;
    ULONG Index;
    if (!Metadata)
        return FALSE;
    Map = (PIMAGE_CHPE_RANGE_ENTRY)((PBYTE)Base + Metadata->CodeMap);
    for (Index = 0; Index < Metadata->CodeMapCount; ++Index)
    {
        ULONG Start = Map[Index].StartOffset;
        if ((Start & 1) && Rva - (Start & ~3UL) < Map[Index].Length)
            return TRUE;
    }
    return FALSE;
}
#endif

BOOLEAN
NTAPI
ChpeGetArm64EcRedirection(PVOID ImageBase,
                          ULONG_PTR SourceRva,
                          PULONG_PTR DestinationRva)
{
    PIMAGE_NT_HEADERS NtHeader;
    ULONG Index;
    ULONG SizeOfImage;
    PIMAGE_ARM64EC_METADATA Metadata;
    PIMAGE_ARM64EC_REDIRECTION_ENTRY Redirection;

    if (!ImageBase || !DestinationRva || SourceRva > MAXULONG)
        return FALSE;

    NtHeader = RtlImageNtHeader(ImageBase);
    if (!NtHeader)
        return FALSE;

    SizeOfImage = NtHeader->OptionalHeader.SizeOfImage;
    Metadata = ChpepGetArm64EcMetadata(ImageBase);
    if (!Metadata ||
        !Metadata->RedirectionMetadata ||
        !Metadata->RedirectionMetadataCount ||
        Metadata->RedirectionMetadata >= SizeOfImage ||
        Metadata->RedirectionMetadataCount >
        (SizeOfImage - Metadata->RedirectionMetadata) / sizeof(*Redirection))
    {
        return FALSE;
    }

    Redirection = (PIMAGE_ARM64EC_REDIRECTION_ENTRY)
        ((PBYTE)ImageBase + Metadata->RedirectionMetadata);
    for (Index = 0; Index < Metadata->RedirectionMetadataCount; Index++)
    {
        if (Redirection[Index].Source == (ULONG)SourceRva)
        {
            if (Redirection[Index].Destination >= SizeOfImage)
                return FALSE;

            *DestinationRva = Redirection[Index].Destination;
            return TRUE;
        }
    }

    return FALSE;
}

BOOLEAN
NTAPI
ChpeCallX64DllMain(PVOID EntryPoint,
                   PVOID BaseAddress,
                   ULONG Reason,
                   PVOID Context)
{
    NTSTATUS Status;

    Status = ChpeInitializeThread();
    if (!NT_SUCCESS(Status))
        return FALSE;

    return (BOOLEAN)ChpepCallX64Routine(EntryPoint,
                                        (ULONG_PTR)BaseAddress,
                                        Reason,
                                        (ULONG_PTR)Context,
                                        0);
}

VOID
NTAPI
ChpeRtlUserThreadStart(PVOID StartAddress, PVOID Parameter)
{
    NTSTATUS InitStatus;
    ULONG_PTR Status;

    if (ChpeIsChpeProcess() && ChpeIsEmulatorReady())
    {
        InitStatus = ChpeInitializeThread();
        if (!NT_SUCCESS(InitStatus))
        {
            RtlExitUserThread(InitStatus);
        }

        Status = ChpepCallX64Routine(StartAddress,
                                     (ULONG_PTR)Parameter,
                                     0,
                                     0,
                                     0);
    }
    else
    {
        Status = ((ULONG_PTR (NTAPI *)(PVOID))StartAddress)(Parameter);
    }

    RtlExitUserThread((NTSTATUS)Status);
}

NTSTATUS
WINAPI
RtlWow64GetCurrentCpuArea(USHORT *Machine, void **Context, void **CpuArea)
{
    PCHPE_V2_CPU_AREA_INFO Area;

#ifdef ENABLE_FEX_ARM64EC
    if (!ChpeIsEmulatorReady())
        return LdrpGetGuestCpuArea(Machine, Context, CpuArea);
#endif
    Area = ChpepGetCurrentCpuArea();

    if (!Area)
        return STATUS_NOT_SUPPORTED;

    if (Machine)
        *Machine = IMAGE_FILE_MACHINE_AMD64;

    if (Context)
        *Context = Area->ContextAmd64;

    if (CpuArea)
        *CpuArea = Area;

    return STATUS_SUCCESS;
}

/*
 * Notify the CHPE emulator of a memory allocation.
 */
VOID
NTAPI
ChpeNotifyMemoryAlloc(PVOID Address, SIZE_T Size, ULONG Type,
                      ULONG Prot, BOOLEAN After, NTSTATUS Status)
{
    if (!ChpeEmulatorLoaded || pChpeNotifyMemoryAlloc == NULL)
        return;
    pChpeNotifyMemoryAlloc(Address, Size, Type, Prot, After, Status);
}

/*
 * Notify the CHPE emulator of a memory free.
 */
VOID
NTAPI
ChpeNotifyMemoryFree(PVOID Address, SIZE_T Size, ULONG FreeType,
                     BOOLEAN After, NTSTATUS Status)
{
    if (!ChpeEmulatorLoaded || pChpeNotifyMemoryFree == NULL)
        return;
    pChpeNotifyMemoryFree(Address, Size, FreeType, After, Status);
}

/*
 * Notify the CHPE emulator of a memory protection change.
 */
VOID
NTAPI
ChpeNotifyMemoryProtect(PVOID Address, SIZE_T Size, ULONG NewProt,
                        BOOLEAN After, NTSTATUS Status)
{
    if (!ChpeEmulatorLoaded || pChpeNotifyMemoryProtect == NULL)
        return;
    pChpeNotifyMemoryProtect(Address, Size, NewProt, After, Status);
}

/*
 * Notify the CHPE emulator of a section mapping.
 */
NTSTATUS
NTAPI
ChpeNotifyMapViewOfSection(PVOID Unk1, PVOID Address, PVOID Unk2,
                           SIZE_T Size, ULONG AllocType, ULONG Prot)
{
    if (!ChpeEmulatorLoaded || pChpeNotifyMapViewOfSection == NULL)
        return STATUS_SUCCESS;
    return pChpeNotifyMapViewOfSection(Unk1, Address, Unk2, Size, AllocType, Prot);
}

/*
 * Notify the CHPE emulator of a section unmapping.
 */
VOID
NTAPI
ChpeNotifyUnmapViewOfSection(PVOID Address, BOOLEAN After, NTSTATUS Status)
{
    if (!ChpeEmulatorLoaded || pChpeNotifyUnmapViewOfSection == NULL)
        return;
    pChpeNotifyUnmapViewOfSection(Address, After, Status);
}

/*
 * Flush the instruction cache for a range.
 */
VOID
NTAPI
ChpeFlushInstructionCache(const void *Address, SIZE_T Size)
{
    if (!ChpeEmulatorLoaded || pChpeFlushInstructionCache == NULL)
        return;
    pChpeFlushInstructionCache(Address, Size);
}

#ifdef ENABLE_FEX_ARM64EC
BOOLEAN NTAPI
RtlIsEcCode(ULONG_PTR Address)
{
    ULONG_PTR Page = Address >> PAGE_SHIFT;
    PULONGLONG Bitmap = ChpeEcCodeBitmap;
    return Bitmap && Address <= (ULONG_PTR)MI_HIGHEST_USER_ADDRESS &&
           ChpepIsBitmapPageCommitted(Page >> CHPE_BITMAP_PAGE_SHIFT) &&
           (Bitmap[Page / 64] & (1ULL << (Page % 64))) != 0;
}

/*
 * CHPEv2 shared section layout and dispatch adapted from LiberNT and
 * Wine dlls/ntdll/signal_arm64ec.c, Copyright 2023 Alexandre Julliard.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define CHPE_QUEUE_SIZE 0x4000
#define CHPE_QUEUE_FLUSH 0x80000000UL

typedef struct
{
    ULONG Next, Id;
    ULONG64 Address, Size;
    ULONG Args[4];
} CHPE_WORK;

typedef struct
{
    volatile LONG64 Free, Pending;
    ULONG64 Reserved[4];
    CHPE_WORK Entries[(CHPE_QUEUE_SIZE - 48) / sizeof(CHPE_WORK)];
} CHPE_QUEUE;

static struct
{
    ULONG Flags;
    USHORT NativeMachine, GuestMachine;
    HANDLE Section;
    CHPE_QUEUE *Queue;
    ULONG64 Reserved;
} ChpeProcessInfo;

C_ASSERT(sizeof(ChpeProcessInfo) == 32);
C_ASSERT(FIELD_OFFSET(CHPE_QUEUE, Entries) == 48);
C_ASSERT(sizeof(CHPE_WORK) == 40);

enum
{
    ChpePreAlloc, ChpePostAlloc, ChpePreFree, ChpePostFree,
    ChpePreProtect, ChpePostProtect, ChpeFlush, ChpeFlushHeavy, ChpeWrite
};

/* Each header contains a relative offset and a generation counter.
 * The two lists have different origins even within a single mapping. */
static VOID
ChpepRecycleWork(CHPE_QUEUE *Queue, CHPE_WORK *Work)
{
    ULONG Offset = (ULONG)((PBYTE)Work - (PBYTE)Queue);
    ULONG64 Previous, Next;
    do
    {
        Previous = InterlockedCompareExchange64(&Queue->Free, 0, 0);
        Work->Next = (ULONG)Previous & ~CHPE_QUEUE_FLUSH;
        Next = ((Previous >> 32) + 1) << 32 | Offset;
    } while ((ULONG64)InterlockedCompareExchange64(&Queue->Free, Next, Previous) != Previous);
}

static NTSTATUS
ChpepCreateWorkQueue(VOID)
{
    LARGE_INTEGER MaximumSize;
    SIZE_T Size = CHPE_QUEUE_SIZE;
    CHPE_QUEUE *Queue = NULL;
    HANDLE Section;
    NTSTATUS Status;
    ULONG Index;

    MaximumSize.QuadPart = Size;
    Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, &MaximumSize,
                             PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtMapViewOfSection(Section, NtCurrentProcess(), (PVOID *)&Queue, 0, 0,
                                NULL, &Size, ViewShare, MEM_TOP_DOWN, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Section);
        return Status;
    }
    for (Index = 0; Index < RTL_NUMBER_OF(Queue->Entries); ++Index)
        ChpepRecycleWork(Queue, &Queue->Entries[Index]);

    ChpeProcessInfo.NativeMachine = IMAGE_FILE_MACHINE_ARM64;
    ChpeProcessInfo.GuestMachine = IMAGE_FILE_MACHINE_AMD64;
    ChpeProcessInfo.Section = Section;
    ChpeProcessInfo.Queue = Queue;
    InterlockedExchangePointer(&NtCurrentPeb()->ChpeV2ProcessInfo, &ChpeProcessInfo);
    return STATUS_SUCCESS;
}

static VOID
ChpepDestroyWorkQueue(VOID)
{
    if (!ChpeProcessInfo.Queue)
        return;

    InterlockedExchangePointer(&NtCurrentPeb()->ChpeV2ProcessInfo, NULL);
    NtUnmapViewOfSection(NtCurrentProcess(), ChpeProcessInfo.Queue);
    NtClose(ChpeProcessInfo.Section);
    RtlZeroMemory(&ChpeProcessInfo, sizeof(ChpeProcessInfo));
}

static VOID
ChpepDispatchWork(const CHPE_WORK *Work)
{
    PVOID Address = (PVOID)(ULONG_PTR)Work->Address;
    const ULONG *Args = Work->Args;
    switch (Work->Id)
    {
        case ChpePreAlloc:
        case ChpePostAlloc:
            pChpeNotifyMemoryAlloc(Address, Work->Size, Args[0], Args[1],
                                   Work->Id == ChpePostAlloc, Args[2]);
            break;
        case ChpePreFree:
        case ChpePostFree:
            pChpeNotifyMemoryFree(Address, Work->Size, Args[0], Work->Id == ChpePostFree, Args[1]);
            break;
        case ChpePreProtect:
        case ChpePostProtect:
            pChpeNotifyMemoryProtect(Address, Work->Size, Args[0], Work->Id == ChpePostProtect, Args[1]);
            break;
        case ChpeFlush:
            pChpeFlushInstructionCache(Address, Work->Size);
            break;
        case ChpeFlushHeavy:
            pChpeFlushInstructionCacheHeavy(Address, Work->Size);
            break;
        case ChpeWrite:
            pChpeNotifyMemoryDirty(Address, Work->Size);
            break;
    }
}

VOID WINAPI
ProcessPendingCrossProcessEmulatorWork(VOID)
{
    CHPE_QUEUE *Queue = ChpeProcessInfo.Queue;
    ULONG64 Previous, Next;
    ULONG Offset, Count = 0, Index;
    USHORT Batch[RTL_NUMBER_OF(Queue->Entries)];
    BOOLEAN Seen[RTL_NUMBER_OF(Queue->Entries)] = {FALSE};
    BOOLEAN Flush;

    if (!ChpeEmulatorLoaded || !Queue)
        return;
    do
    {
        Previous = InterlockedCompareExchange64(&Queue->Pending, 0, 0);
        if (!(ULONG)Previous)
            return;
        Next = ((Previous >> 32) + 1) << 32;
    } while ((ULONG64)InterlockedCompareExchange64(&Queue->Pending, Next, Previous) != Previous);

    /* Detach the LIFO batch and process in submission order. Validate
     * offsets in the shared mapping before reading or recycling entries. */
    Flush = ((ULONG)Previous & CHPE_QUEUE_FLUSH) != 0;
    Offset = (ULONG)Previous & ~CHPE_QUEUE_FLUSH;
    while (Offset)
    {
        ULONG Relative = Offset - (FIELD_OFFSET(CHPE_QUEUE, Entries) - FIELD_OFFSET(CHPE_QUEUE, Pending));
        Index = Relative / sizeof(CHPE_WORK);
        if (Relative % sizeof(CHPE_WORK) || Index >= RTL_NUMBER_OF(Batch) || Seen[Index])
        {
            Flush = TRUE;
            break;
        }
        Seen[Index] = TRUE;
        Batch[Count++] = (USHORT)Index;
        Offset = Queue->Entries[Index].Next;
    }
    if (Flush)
        pChpeFlushInstructionCacheHeavy(NULL, 0);
    while (Count)
    {
        CHPE_WORK *Work = &Queue->Entries[Batch[--Count]];
        if (!Flush)
            ChpepDispatchWork(Work);
        ChpepRecycleWork(Queue, Work);
    }
}
#endif

#endif /* _M_ARM64 */
