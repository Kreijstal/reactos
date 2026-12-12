/*
 * ReactOS ARM64 WoW64 bridge to FEX
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Guest APC and callback layouts adapted from Wine / LiberNT wow64/syscall.c,
 * Copyright 2021 Alexandre Julliard. BTCpu ABI from FEX's Windows WOW64 front end.
 */
#include "../ros_wow64_private.h"
#include "fex.h"
#include <pseh/pseh2.h>

/* Windows 10 2004 prefix shared by FEX and ntdll/arm64/wow64.c. */
typedef struct
{
    ULONG Size, Reserved[3];
    ULONG64 Reserved2;
    ULONG64 LdrInitializeThunk, KiUserExceptionDispatcher, KiUserApcDispatcher;
    ULONG64 KiUserCallbackDispatcher, RtlUserThreadStart, QueryDebugInfo, NtdllHandle;
} GUEST_INIT_BLOCK;
C_ASSERT(FIELD_OFFSET(GUEST_INIT_BLOCK, NtdllHandle) == 0x48);
extern DECLSPEC_IMPORT GUEST_INIT_BLOCK LdrSystemDllInitBlock;

typedef struct
{
    ULONG NativeSystemPageSize, CpuFlags, Wow64ExecuteFlags, Reserved;
    ULONG64 SectionHandle, CrossProcessWorkList;
    USHORT NativeMachineType, EmulatedMachineType;
} GUEST_INFO;
C_ASSERT(sizeof(GUEST_INFO) == 40);
C_ASSERT(FIELD_OFFSET(TEB, WowTebOffset) == 0x180c);

typedef struct
{
    USHORT Flags, Machine;
    WOW64_CONTEXT Context;
    PVOID ContextEx;
} GUEST_CPU;
C_ASSERT(FIELD_OFFSET(GUEST_CPU, Context) == 4);
C_ASSERT(FIELD_OFFSET(GUEST_CPU, ContextEx) == 720);

NTSYSAPI NTSTATUS NTAPI RtlCreateUserStack(SIZE_T, SIZE_T, ULONG, SIZE_T, SIZE_T, PINITIAL_TEB);
NTSYSAPI VOID NTAPI RtlFreeUserStack(PVOID);
static GUEST_INFO GuestInfo;
WOW64_FEX_BACKEND Fex;


PVOID Wow64FexGuestNtdll(VOID)
{
    if (LdrSystemDllInitBlock.Size < sizeof(GUEST_INIT_BLOCK) ||
        LdrSystemDllInitBlock.NtdllHandle > MAXULONG)
        return NULL;
    return (PVOID)LdrSystemDllInitBlock.NtdllHandle;
}

NTSTATUS Wow64FexProcessInit(VOID)
{
    WCHAR Path[MAX_PATH];
    UNICODE_STRING Name;
    PVOID Module;
    NTSTATUS Status;
    LONG Length;

    Length = _snwprintf(Path, RTL_NUMBER_OF(Path), L"%ls\\System32\\wow64fex.dll",
                        SharedUserData->NtSystemRoot);
    if (Length < 0 || Length >= RTL_NUMBER_OF(Path))
        return STATUS_NAME_TOO_LONG;
    RtlInitUnicodeString(&Name, Path);
    Status = LdrLoadDll(NULL, 0, &Name, &Module);
    if (!NT_SUCCESS(Status))
        return Status;

#define RESOLVE(Field) do { \
    ANSI_STRING Symbol = RTL_CONSTANT_STRING("BTCpu" #Field); \
    Status = LdrGetProcedureAddress(Module, &Symbol, 0, (PVOID *)&Fex.Field); \
    if (!NT_SUCCESS(Status)) return Status; \
} while (0)
    RESOLVE(ProcessInit);
    RESOLVE(ThreadInit);
    RESOLVE(Simulate);
    RESOLVE(GetBopCode);
    RESOLVE(GetContext);
    RESOLVE(SetContext);
    RESOLVE(SuspendLocalThread);
    RESOLVE(ResetToConsistentState);
    RESOLVE(FlushInstructionCache2);
    RESOLVE(NotifyMemoryAlloc);
    RESOLVE(NotifyMemoryProtect);
    RESOLVE(NotifyMemoryFree);
    RESOLVE(NotifyMemoryDirty);
    RESOLVE(NotifyUnmapViewOfSection);
    RESOLVE(NotifyMapViewOfSection);
    RESOLVE(NotifyReadFile);
    RESOLVE(ThreadTerm);
    RESOLVE(ProcessTerm);
#undef RESOLVE

    GuestInfo.NativeSystemPageSize = PAGE_SIZE;
    GuestInfo.NativeMachineType = IMAGE_FILE_MACHINE_ARM64;
    GuestInfo.EmulatedMachineType = IMAGE_FILE_MACHINE_I386;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO] = &GuestInfo;
    Fex.ProcessInit();
    return STATUS_SUCCESS;
}

/* The initial ARM64 APC is placed below Native.Sp. Keep the captured
 * guest arguments above it on the new native stack, including while
 * suspended. No pointer into the creating thread's stack survives. */
typedef struct
{
    INITIAL_TEB32 Stack;
    WOW64_CONTEXT Context;
} GUEST_START;

typedef struct
{
    ULONG Routine, NormalContext, SystemArgument1, SystemArgument2;
    WOW64_CONTEXT Saved;
} GUEST_APC;

C_ASSERT(FIELD_OFFSET(GUEST_APC, Saved) == 16);

/* This PC identifies a thread created by the guest. The loader normally
 * enters simulation before returning to this native continuation. */
static ULONG NTAPI
GuestStartFailed(PVOID Parameter)
{
    RtlExitUserThread(STATUS_UNSUCCESSFUL);
}

static NTSTATUS
ValidateGuestStart(const GUEST_START *Start)
{
    const INITIAL_TEB32 *Stack = &Start->Stack;
    const WOW64_CONTEXT *Context = &Start->Context;
    MEMORY_BASIC_INFORMATION Info;
    ULONG_PTR Frame;
    NTSTATUS Status;

    if (Stack->PreviousStackBase || Stack->PreviousStackLimit ||
        (Context->ContextFlags & WOW64_CONTEXT_XSTATE) == WOW64_CONTEXT_XSTATE)
        return STATUS_NOT_SUPPORTED;
    if ((Context->ContextFlags & WOW64_CONTEXT_CONTROL) != WOW64_CONTEXT_CONTROL ||
        !Context->Eip || !Stack->AllocatedStackBase ||
        Stack->AllocatedStackBase > Stack->StackLimit ||
        Stack->StackLimit >= Stack->StackBase || Context->Esp > Stack->StackBase)
        return STATUS_INVALID_PARAMETER;
    /* FEX currently mirrors the LDT to its 32-entry GDT. */
    if ((Context->ContextFlags & WOW64_CONTEXT_SEGMENTS) == WOW64_CONTEXT_SEGMENTS &&
        (USHORT)Context->SegFs >= 32 * 8)
        return STATUS_NOT_SUPPORTED;
    if (Context->Esp < sizeof(GUEST_APC) + 16)
        return STATUS_STACK_OVERFLOW;
    Frame = (Context->Esp - sizeof(GUEST_APC) - 16) & ~(ULONG_PTR)15;
    if (Frame < Stack->StackLimit)
        return STATUS_STACK_OVERFLOW;

    Status = NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)Frame, MemoryBasicInformation,
                                  &Info, sizeof(Info), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if ((ULONG_PTR)Info.AllocationBase != Stack->AllocatedStackBase ||
        Info.State != MEM_COMMIT || (Info.Protect & PAGE_GUARD) ||
        !(Info.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) ||
        (ULONG_PTR)Info.BaseAddress + Info.RegionSize < Context->Esp)
        return STATUS_INVALID_ADDRESS;
    return STATUS_SUCCESS;
}

static NTSTATUS
InitializeGuestThread(const GUEST_START *Start)
{
    PTEB Teb = NtCurrentTeb();
    PTEB32 Guest = NtCurrentTeb32();
    PPEB32 Peb32 = NULL;
    PIMAGE_NT_HEADERS32 Image;
    INITIAL_TEB Stack;
    GUEST_CPU Cpu = {0};
    PWOW64_CONTEXT Context = &Cpu.Context;
    GUEST_APC Frame = {0};
    ULONG_PTR Address;
    PULONG Args;
    PVOID Bop;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessWow64Information,
                                       &Peb32, sizeof(Peb32), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (!Peb32 || (ULONG_PTR)Peb32 > MAXULONG || (ULONG_PTR)Guest > MAXULONG ||
        (PUCHAR)Teb + Teb->WowTebOffset != (PUCHAR)Guest)
        return STATUS_INVALID_ADDRESS;
    Image = (PIMAGE_NT_HEADERS32)RtlImageNtHeader(NtCurrentPeb()->ImageBaseAddress);
    if (!Image || Image->FileHeader.Machine != IMAGE_FILE_MACHINE_I386)
        return STATUS_INVALID_IMAGE_FORMAT;

    Bop = Fex.GetBopCode();
    if (!Bop || (ULONG_PTR)Bop > MAXULONG)
        return STATUS_INVALID_ADDRESS;

    if (Start)
    {
        Status = ValidateGuestStart(Start);
        if (!NT_SUCCESS(Status))
            return Status;
        Stack.StackBase = ULongToPtr(Start->Stack.StackBase);
        Stack.StackLimit = ULongToPtr(Start->Stack.StackLimit);
        Stack.AllocatedStackBase = ULongToPtr(Start->Stack.AllocatedStackBase);
    }
    else
    {
        Status = RtlCreateUserStack(max(0x10000, Image->OptionalHeader.SizeOfStackCommit),
                                    Image->OptionalHeader.SizeOfStackReserve, 0x7fffffff,
                                    PAGE_SIZE, 0x10000, &Stack);
        if (!NT_SUCCESS(Status))
            return Status;
        if ((ULONG_PTR)Stack.StackBase > 0x80000000ULL)
        {
            RtlFreeUserStack(Stack.AllocatedStackBase);
            return STATUS_CONFLICTING_ADDRESSES;
        }
    }

    Guest->NtTib.Self = PtrToUlong(Guest);
    Guest->NtTib.StackBase = PtrToUlong(Stack.StackBase);
    Guest->NtTib.StackLimit = PtrToUlong(Stack.StackLimit);
    Guest->NtTib.ExceptionList = MAXULONG;
    Guest->DeallocationStack = PtrToUlong(Stack.AllocatedStackBase);
    Guest->ProcessEnvironmentBlock = PtrToUlong(Peb32);
    Guest->ClientId.UniqueProcess = HandleToULong(Teb->ClientId.UniqueProcess);
    Guest->ClientId.UniqueThread = HandleToULong(Teb->ClientId.UniqueThread);
    Guest->StaticUnicodeString.MaximumLength = sizeof(Guest->StaticUnicodeBuffer);
    Guest->StaticUnicodeString.Buffer = PtrToUlong(Guest->StaticUnicodeBuffer);

    Guest->WOW32Reserved = PtrToUlong(Bop);

    Context->ContextFlags = WOW64_CONTEXT_FULL | WOW64_CONTEXT_EXTENDED_REGISTERS;
    Context->SegCs = 0x23;
    Context->SegFs = 0x53;
    Context->SegSs = Context->SegDs = Context->SegEs = Context->SegGs = 0x2b;
    Context->EFlags = 0x202;
    *(USHORT *)Context->ExtendedRegisters = 0x27f;
    *(ULONG *)(Context->ExtendedRegisters + 24) = 0x1f80;
    if (Start)
    {
        /* NtContinue consumes exactly the supplied register groups after
         * guest loader callbacks. Keep the original argument stack intact. */
        Frame.Saved = Start->Context;
    }
    else
    {
        Args = (PULONG)Stack.StackBase - 4;
        Args[0] = 0;
        Args[1] = Peb32->ImageBaseAddress + Image->OptionalHeader.AddressOfEntryPoint;
        Args[2] = PtrToUlong(Peb32);
        Frame.Saved = *Context;
        Frame.Saved.Eip = (ULONG)LdrSystemDllInitBlock.RtlUserThreadStart;
        Frame.Saved.Esp = PtrToUlong(Args);
    }

    /* Leave room for KiUserApcDispatcher's registration record above
     * the aligned CONTEXT. Write through NT so a decommitted stack fails
     * the new thread without faulting the native loader. */
    Address = (Frame.Saved.Esp - sizeof(Frame) - 16) & ~(ULONG_PTR)15;
    Frame.Routine = (ULONG)LdrSystemDllInitBlock.LdrInitializeThunk;
    Frame.SystemArgument1 = (ULONG)LdrSystemDllInitBlock.NtdllHandle;
    Status = NtWriteVirtualMemory(NtCurrentProcess(), (PVOID)Address, &Frame, sizeof(Frame), NULL);
    if (!NT_SUCCESS(Status))
    {
        if (!Start)
            RtlFreeUserStack(Stack.AllocatedStackBase);
        return Status;
    }
    Context->Esp = (ULONG)Address;
    Context->Eip = (ULONG)LdrSystemDllInitBlock.KiUserApcDispatcher;
    Cpu.Machine = IMAGE_FILE_MACHINE_I386;
    Teb->TlsSlots[WOW64_TLS_CPURESERVED] = &Cpu;
    Teb->TlsSlots[WOW64_TLS_WOW64INFO] = &GuestInfo;
    Fex.ThreadInit();
    Fex.Simulate();
    Teb->TlsSlots[WOW64_TLS_CPURESERVED] = NULL;
    return STATUS_UNSUCCESSFUL;
}

NTSTATUS Wow64FexThreadInit(PCONTEXT Native)
{
    if (Native && Native->Pc == (ULONG_PTR)GuestStartFailed)
    {
        ULONG_PTR Base = (ULONG_PTR)NtCurrentTeb()->NtTib.StackBase;
        GUEST_START Start;
        if (Native->Sp != ((Base - sizeof(Start)) & ~(ULONG_PTR)15))
            RtlExitUserThread(STATUS_INVALID_ADDRESS);
        Start = *(const GUEST_START *)(ULONG_PTR)Native->Sp;
        /* The caller treats a returned error as process startup failure. */
        RtlExitUserThread(InitializeGuestThread(&Start));
    }
    return InitializeGuestThread(NULL);
}

NTSTATUS WINAPI wow64_NtContinue(UINT *Args)
{
    PWOW64_CONTEXT Context = get_ptr(&Args);
    BOOLEAN Alert = get_ulong(&Args);
    NTSTATUS Status = Fex.SetContext(NtCurrentThread(), NtCurrentProcess(), NULL, Context);
    if (NT_SUCCESS(Status) && Alert)
        NtTestAlert();
    return Status;
}

NTSTATUS WINAPI wow64_NtGetContextThread(UINT *Args)
{
    HANDLE Thread = get_handle(&Args);
    return Fex.GetContext(Thread, NtCurrentProcess(), NULL, get_ptr(&Args));
}

NTSTATUS WINAPI wow64_NtSetContextThread(UINT *Args)
{
    HANDLE Thread = get_handle(&Args);
    return Fex.SetContext(Thread, NtCurrentProcess(), NULL, get_ptr(&Args));
}

NTSTATUS WINAPI wow64_NtCreateThread(UINT *Args)
{
    PULONG Thread32 = get_ptr(&Args);
    ACCESS_MASK Access = get_ulong(&Args);
    POBJECT_ATTRIBUTES32 Attributes32 = get_ptr(&Args);
    HANDLE Process = LongToHandle((LONG)get_ulong(&Args));
    PCLIENT_ID32 Id32 = get_ptr(&Args);
    PWOW64_CONTEXT Context32 = get_ptr(&Args);
    PINITIAL_TEB32 Stack32 = get_ptr(&Args);
    BOOLEAN Suspended = get_ulong(&Args);
    struct object_attr64 Attributes;
    POBJECT_ATTRIBUTES ObjectAttributes;
    PROCESS_BASIC_INFORMATION Info;
    GUEST_START Start, *Captured;
    INITIAL_TEB Stack;
    CONTEXT Native;
    CLIENT_ID Id;
    HANDLE Thread;
    NTSTATUS Status;

    if (!Thread32 || !Context32 || !Stack32)
        return STATUS_INVALID_PARAMETER;
    /* Capture and probe before allocating the native stack. The outer
     * Wow64SystemServiceEx exception handler translates access faults. */
    Start.Context = *Context32;
    Start.Stack = *Stack32;
    ObjectAttributes = objattr_32to64(&Attributes, Attributes32);
    *(volatile ULONG *)Thread32 = *(volatile ULONG *)Thread32;
    if (Id32)
        *(volatile CLIENT_ID32 *)Id32 = *(volatile CLIENT_ID32 *)Id32;

    /* Keep a reference to the same process object through creation.
     * A guest may close its original handle while this call is in flight. */
    if (Process != NtCurrentProcess())
    {
        Status = NtDuplicateObject(NtCurrentProcess(), Process, NtCurrentProcess(),
                                   &Process, 0, 0, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            return Status;
        Status = NtQueryInformationProcess(Process, ProcessBasicInformation,
                                           &Info, sizeof(Info), NULL);
        if (NT_SUCCESS(Status) && Info.UniqueProcessId != (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess)
            Status = STATUS_NOT_SUPPORTED;
        if (!NT_SUCCESS(Status))
        {
            NtClose(Process);
            return Status;
        }
    }

    /* Interpret the stack addresses only after confirming the guest
     * belongs to this process. Native stack sizes must be explicit since
     * ARM64 RTL cannot infer them from the guest PE32 optional header. */
    Status = ValidateGuestStart(&Start);
    if (NT_SUCCESS(Status))
        Status = RtlCreateUserStack(0x10000, 0x100000, 0, PAGE_SIZE, 0x10000, &Stack);
    if (NT_SUCCESS(Status))
    {
        Captured = (GUEST_START *)(((ULONG_PTR)Stack.StackBase - sizeof(Start)) & ~(ULONG_PTR)15);
        *Captured = Start;
        RtlInitializeContext(NtCurrentProcess(), &Native, NULL, GuestStartFailed, Captured);
        Status = NtCreateThread(&Thread, Access, ObjectAttributes, Process, &Id,
                                &Native, &Stack, Suspended);
        if (!NT_SUCCESS(Status))
            RtlFreeUserStack(Stack.AllocatedStackBase);
    }
    if (Process != NtCurrentProcess())
        NtClose(Process);
    if (!NT_SUCCESS(Status))
        return Status;

    _SEH2_TRY
    {
        put_client_id(Id32, &Id);
        *Thread32 = HandleToULong(Thread);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
        NtClose(Thread);
    }
    _SEH2_END;
    return Status;
}

NTSTATUS WINAPI Wow64SuspendLocalThread(HANDLE Thread, PULONG Count)
{
    return Fex.SuspendLocalThread(Thread, Count);
}

VOID WINAPI Wow64PrepareForException(PEXCEPTION_RECORD Record, PCONTEXT Context)
{
    EXCEPTION_POINTERS Pointers = {Record, Context};
    if (Fex.ResetToConsistentState)
        Fex.ResetToConsistentState(&Pointers);
}

VOID WINAPI Wow64ProcessPendingCrossProcessItems(VOID)
{
    /* NT's CHPE implementation delivers local changes synchronously.
     * There is no remote queue until NTDLL publishes a work-list section. */
    if (GuestInfo.CrossProcessWorkList)
        Fex.FlushInstructionCache2(NULL, 0);
}

/* The guest dispatcher takes two pointers followed by a private record
 * and context. Neither of the native stack addresses fits in a guest slot. */
static NTSTATUS
DispatchException(PEXCEPTION_RECORD32 Record, PWOW64_CONTEXT Context)
{
    struct
    {
        ULONG RecordAddress, ContextAddress;
        EXCEPTION_RECORD32 Record;
        WOW64_CONTEXT Context;
    } *Frame;
    WOW64_CONTEXT Target = *Context;

    if (Record->NumberParameters > EXCEPTION_MAXIMUM_PARAMETERS ||
        Context->Esp < sizeof(*Frame))
        return STATUS_INVALID_PARAMETER;
    Frame = UlongToPtr((Context->Esp - sizeof(*Frame)) & ~15);
    Frame->Record = *Record;
    Frame->Context = *Context;
    Frame->RecordAddress = PtrToUlong(&Frame->Record);
    Frame->ContextAddress = PtrToUlong(&Frame->Context);
    Target.ContextFlags |= WOW64_CONTEXT_CONTROL;
    Target.Esp = PtrToUlong(Frame);
    Target.Eip = (ULONG)LdrSystemDllInitBlock.KiUserExceptionDispatcher;
    return Fex.SetContext(NtCurrentThread(), NtCurrentProcess(), NULL, &Target);
}

NTSTATUS WINAPI wow64_NtRaiseException(UINT *Args)
{
    PEXCEPTION_RECORD32 Record = get_ptr(&Args);
    PWOW64_CONTEXT Context = get_ptr(&Args);
    if (!get_ulong(&Args))
        return NtTerminateProcess(NtCurrentProcess(), Record->ExceptionCode);
    return DispatchException(Record, Context);
}

BOOLEAN WINAPI Wow64PassExceptionToGuest(PCONTEXT Native, PEXCEPTION_RECORD Record)
{
    WOW64_CONTEXT Context = { WOW64_CONTEXT_ALL };
    EXCEPTION_RECORD32 Guest = {0};
    ULONG Index;

    if (!Fex.GetContext || !NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED] ||
        Record->NumberParameters > EXCEPTION_MAXIMUM_PARAMETERS)
        return FALSE;
    Wow64PrepareForException(Record, Native);
    if (!NT_SUCCESS(Fex.GetContext(NtCurrentThread(), NtCurrentProcess(), NULL, &Context)))
        return FALSE;
    Guest.ExceptionCode = Record->ExceptionCode;
    Guest.ExceptionFlags = Record->ExceptionFlags;
    Guest.ExceptionAddress = Context.Eip;
    Guest.NumberParameters = Record->NumberParameters;
    for (Index = 0; Index < Record->NumberParameters; ++Index)
        Guest.ExceptionInformation[Index] = (ULONG)Record->ExceptionInformation[Index];
    if (!NT_SUCCESS(DispatchException(&Guest, &Context)))
        return FALSE;
    Fex.Simulate();
    return FALSE;
}

NTSTATUS WINAPI
Wow64KiUserCallbackDispatcher(ULONG Id, PVOID Args, ULONG Length,
                              PVOID *Return, PULONG ReturnLength)
{
    WOW64_CONTEXT Original = { WOW64_CONTEXT_ALL }, Target;
    USER_CALLBACK_FRAME Frame;
    PTEB Teb = NtCurrentTeb();
    PTEB32 Guest = NtCurrentTeb32();
    ULONG Registration = Guest->NtTib.ExceptionList;
    PULONG Stack;
    NTSTATUS Status;

    Status = Fex.GetContext(NtCurrentThread(), NtCurrentProcess(), NULL, &Original);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Original.Esp < 32 || Length > Original.Esp - 32)
        return STATUS_STACK_OVERFLOW;
    Target = Original;
    Stack = UlongToPtr((Original.Esp - 28 - Length) & ~15);
    Stack[0] = Original.Eip;
    Stack[1] = Id;
    Stack[2] = PtrToUlong(Stack + 7);
    Stack[3] = Length;
    Stack[6] = Original.Esp;
    if (Length)
        RtlCopyMemory(Stack + 7, Args, Length);
    Target.Eip = (ULONG)LdrSystemDllInitBlock.KiUserCallbackDispatcher;
    Target.Esp = PtrToUlong(Stack);
    Status = Fex.SetContext(NtCurrentThread(), NtCurrentProcess(), NULL, &Target);
    if (!NT_SUCCESS(Status))
        return Status;

    Frame.prev_frame = Teb->TlsSlots[WOW64_TLS_USERCALLBACKDATA];
    Frame.temp_list = Teb->TlsSlots[WOW64_TLS_TEMPLIST];
    Frame.ret_ptr = Return;
    Frame.ret_len = ReturnLength;
    Frame.status = STATUS_UNSUCCESSFUL;
    Teb->TlsSlots[WOW64_TLS_USERCALLBACKDATA] = &Frame;
    Teb->TlsSlots[WOW64_TLS_TEMPLIST] = NULL;
    if (!setjmp(Frame.jmpbuf))
        Fex.Simulate();
    Wow64FreeTempData();
    Guest->NtTib.ExceptionList = Registration;
    Teb->TlsSlots[WOW64_TLS_USERCALLBACKDATA] = Frame.prev_frame;
    Teb->TlsSlots[WOW64_TLS_TEMPLIST] = Frame.temp_list;
    Status = Fex.SetContext(NtCurrentThread(), NtCurrentProcess(), NULL, &Original);
    return NT_SUCCESS(Status) ? Frame.status : Status;
}
