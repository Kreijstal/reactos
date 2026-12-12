/*
 * ReactOS ARM64 WoW64 bridge to FEX
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Guest APC and callback layouts adapted from Wine / LiberNT wow64/syscall.c,
 * Copyright 2021 Alexandre Julliard. BTCpu ABI from FEX's Windows WOW64 front end.
 */
#include "../ros_wow64_private.h"
#include "fex.h"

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

NTSTATUS Wow64FexThreadInit(PCONTEXT Native)
{
    PTEB Teb = NtCurrentTeb();
    PTEB32 Guest = NtCurrentTeb32();
    PPEB32 Peb32 = NULL;
    PIMAGE_NT_HEADERS32 Image;
    INITIAL_TEB Stack;
    GUEST_CPU Cpu = {0};
    PWOW64_CONTEXT Context = &Cpu.Context, Saved;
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

    Cpu.Machine = IMAGE_FILE_MACHINE_I386;
    Teb->TlsSlots[WOW64_TLS_CPURESERVED] = &Cpu;
    Teb->TlsSlots[WOW64_TLS_WOW64INFO] = &GuestInfo;
    Fex.ThreadInit();
    Bop = Fex.GetBopCode();
    if (!Bop || (ULONG_PTR)Bop > MAXULONG)
        return STATUS_INVALID_ADDRESS;
    Guest->WOW32Reserved = PtrToUlong(Bop);

    Context->ContextFlags = WOW64_CONTEXT_FULL | WOW64_CONTEXT_EXTENDED_REGISTERS;
    Context->SegCs = 0x23;
    Context->SegFs = 0x53;
    Context->SegSs = Context->SegDs = Context->SegEs = Context->SegGs = 0x2b;
    Context->EFlags = 0x202;
    *(USHORT *)Context->ExtendedRegisters = 0x27f;
    *(ULONG *)(Context->ExtendedRegisters + 24) = 0x1f80;
    Args = (PULONG)Stack.StackBase - 4;
    Args[0] = 0;
    Args[1] = Peb32->ImageBaseAddress + Image->OptionalHeader.AddressOfEntryPoint;
    Args[2] = PtrToUlong(Peb32);
    Context->Eip = (ULONG)LdrSystemDllInitBlock.RtlUserThreadStart;
    Context->Esp = PtrToUlong(Args);

    /* KiUserApcDispatcher saves a registration record above the aligned context. */
    Saved = (PWOW64_CONTEXT)(((ULONG_PTR)Args - 16 - sizeof(*Saved)) & ~(ULONG_PTR)15);
    *Saved = *Context;
    Args = (PULONG)Saved - 4;
    Args[0] = (ULONG)LdrSystemDllInitBlock.LdrInitializeThunk;
    Args[1] = 0;
    Args[2] = (ULONG)LdrSystemDllInitBlock.NtdllHandle;
    Args[3] = 0;
    Context->Esp = PtrToUlong(Args);
    Context->Eip = (ULONG)LdrSystemDllInitBlock.KiUserApcDispatcher;
    Fex.Simulate();
    Teb->TlsSlots[WOW64_TLS_CPURESERVED] = NULL;
    return STATUS_UNSUCCESSFUL;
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
    /* The kernel only accepts native ARM64 contexts in NtCreateThread. */
    return STATUS_NOT_SUPPORTED;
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
