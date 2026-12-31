/*
 * PROJECT:         ReactOS Kernel
 * LICENSE:         GPL - See COPYING in the top level directory
 * FILE:            ntoskrnl/ke/amd64/except.c
 * PURPOSE:         Exception Dispatching for amd64
 * PROGRAMMER:      Timo Kreuzer (timo.kreuzer@reactos.org)
 *                  Alex Ionescu (alex.ionescu@reactos.org)
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

extern KI_INTERRUPT_DISPATCH_ENTRY KiUnexpectedRange[256];

/* GLOBALS *******************************************************************/

KIDT_INIT KiInterruptInitTable[] =
{
  /* Id,   Dpl,  IST,  ServiceRoutine */
    {0x00, 0x00, 0x00, KiDivideErrorFault},
    {0x01, 0x00, 0x00, KiDebugTrapOrFault},
    {0x02, 0x00, 0x03, KiNmiInterrupt},
    {0x03, 0x03, 0x00, KiBreakpointTrap},
    {0x04, 0x03, 0x00, KiOverflowTrap},
    {0x05, 0x00, 0x00, KiBoundFault},
    {0x06, 0x00, 0x00, KiInvalidOpcodeFault},
    {0x07, 0x00, 0x00, KiNpxNotAvailableFault},
    {0x08, 0x00, 0x01, KiDoubleFaultAbort},
    {0x09, 0x00, 0x00, KiNpxSegmentOverrunAbort},
    {0x0A, 0x00, 0x00, KiInvalidTssFault},
    {0x0B, 0x00, 0x00, KiSegmentNotPresentFault},
    {0x0C, 0x00, 0x00, KiStackFault},
    {0x0D, 0x00, 0x00, KiGeneralProtectionFault},
    {0x0E, 0x00, 0x00, KiPageFault},
    {0x10, 0x00, 0x00, KiFloatingErrorFault},
    {0x11, 0x00, 0x00, KiAlignmentFault},
    {0x12, 0x00, 0x02, KiMcheckAbort},
    {0x13, 0x00, 0x00, KiXmmException},
    {0x1F, 0x00, 0x00, KiApcInterrupt},
    {0x29, 0x03, 0x00, KiRaiseSecurityCheckFailure},
    {0x2C, 0x03, 0x00, KiRaiseAssertion},
    {0x2D, 0x03, 0x00, KiDebugServiceTrap},
    {0x2F, 0x00, 0x00, KiDpcInterrupt},
    {0xE1, 0x00, 0x00, KiIpiInterrupt},
    {0, 0, 0, 0}
};

KIDTENTRY64 KiIdt[256];
KDESCRIPTOR KiIdtDescriptor = {{0}, sizeof(KiIdt) - 1, KiIdt};


/* FUNCTIONS *****************************************************************/

CODE_SEG("INIT")
VOID
NTAPI
KeInitExceptions(VOID)
{
    int i, j;

    /* Initialize the Idt */
    for (j = i = 0; i < 256; i++)
    {
        ULONG64 Offset;

        if (KiInterruptInitTable[j].InterruptId == i)
        {
            Offset = (ULONG64)KiInterruptInitTable[j].ServiceRoutine;
            KiIdt[i].Dpl = KiInterruptInitTable[j].Dpl;
            KiIdt[i].IstIndex = KiInterruptInitTable[j].IstIndex;
            j++;
        }
        else
        {
            Offset = (ULONG64)&KiUnexpectedRange[i]._Op_push;
            KiIdt[i].Dpl = 0;
            KiIdt[i].IstIndex = 0;
        }
        KiIdt[i].OffsetLow = Offset & 0xffff;
        KiIdt[i].Selector = KGDT64_R0_CODE;
        KiIdt[i].Type = 0x0e;
        KiIdt[i].Reserved0 = 0;
        KiIdt[i].Present = 1;
        KiIdt[i].OffsetMiddle = (Offset >> 16) & 0xffff;
        KiIdt[i].OffsetHigh = (Offset >> 32);
        KiIdt[i].Reserved1 = 0;
    }

    KeGetPcr()->IdtBase = KiIdt;
    __lidt(&KiIdtDescriptor.Limit);
}

/*
 * Where a frame for the 64-bit code of the current thread goes that is entered
 * from user mode at Rsp. The 64-bit code of a WoW64 thread has its own stack:
 * while 32-bit code runs, wow64.dll keeps the stack pointer of that in the CPU
 * area (TEB TlsSlots[1], WOW64_CPU_AREA in dll/wow64/ros_wow64_private.h).
 * There is none yet when the thread starts.
 *
 * Reads user memory, the caller has to protect that with SEH.
 */
ULONG64
NTAPI
KiGetUserFrameStack(
    _In_ USHORT SegCs,
    _In_ ULONG64 Rsp)
{
#ifdef BUILD_WOW64_ENABLED
    PETHREAD Thread = PsGetCurrentThread();
    PTEB Teb = Thread->Tcb.Teb;
    PUCHAR CpuArea;
    ULONG64 ReturnFrame;

    if ((SegCs == (KGDT64_R3_CMCODE | RPL_MASK)) &&
        (PsGetCurrentProcess()->Wow64Process != NULL) &&
        (Teb != NULL))
    {
        CpuArea = Teb->TlsSlots[1];
        if (CpuArea != NULL)
        {
            ProbeForRead(CpuArea, 0x2D8, sizeof(ULONG64));
            ReturnFrame = *(volatile ULONG64 *)(CpuArea + 0x2D0);
            if (ReturnFrame != 0)
                return ReturnFrame;
        }
    }
#endif
    return Rsp;
}

static
BOOLEAN
KiDispatchExceptionToUser(
    IN PKTRAP_FRAME TrapFrame,
    IN PCONTEXT Context,
    IN PEXCEPTION_RECORD ExceptionRecord)
{
    EXCEPTION_RECORD LocalExceptRecord;
    ULONG64 UserRsp, StackPointer;
    PKUSER_EXCEPTION_STACK UserStack;
    PXSAVE_AREA_HEADER UserXState = NULL;
    ULONG XStateLength, FrameSize;

    /* Make sure we have a valid SS */
    if (TrapFrame->SegSs != (KGDT64_R3_DATA | RPL_MASK))
    {
        /* Raise an access violation instead */
        LocalExceptRecord.ExceptionCode = STATUS_ACCESS_VIOLATION;
        LocalExceptRecord.ExceptionFlags = 0;
        LocalExceptRecord.NumberParameters = 0;
        ExceptionRecord = &LocalExceptRecord;
    }

    StackPointer = Context->Rsp;
    _SEH2_TRY
    {
        StackPointer = KiGetUserFrameStack(Context->SegCs, StackPointer);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        /* Stay on the stack the thread runs on */
    }
    _SEH2_END;

    /* Get new stack pointer and align it to 16 bytes */
    FrameSize = sizeof(KUSER_EXCEPTION_STACK);
    UserRsp = (StackPointer - FrameSize) & ~15;

    /* The extended state follows the frame, aligned to 64 bytes for XRSTOR */
    XStateLength = PspGetUserXStateLength();
    if (XStateLength != 0)
    {
        FrameSize = ALIGN_UP_BY(sizeof(KUSER_EXCEPTION_STACK), 64) + XStateLength;
        UserRsp = (StackPointer - FrameSize) & ~63;
        UserXState = (PXSAVE_AREA_HEADER)(UserRsp + FrameSize - XStateLength);
    }

    /* Get pointer to the usermode context, exception record and machine frame */
    UserStack = (PKUSER_EXCEPTION_STACK)UserRsp;

    /* Set up the user-stack */
    _SEH2_TRY
    {
        /* Probe the user stack frame and zero it out */
        ProbeForWrite(UserStack, FrameSize, TYPE_ALIGNMENT(KUSER_EXCEPTION_STACK));
        RtlZeroMemory(UserStack, FrameSize);

        /* Copy Context and ExceptionFrame */
        UserStack->Context = *Context;
        UserStack->ContextEx.All.Offset = -(LONG)sizeof(CONTEXT);
        UserStack->ContextEx.All.Length =
            FIELD_OFFSET(KUSER_EXCEPTION_STACK, ExceptionRecord);
        UserStack->ContextEx.Legacy.Offset = -(LONG)sizeof(CONTEXT);
        UserStack->ContextEx.Legacy.Length = sizeof(CONTEXT);
        UserStack->ExceptionRecord = *ExceptionRecord;

        /* The handlers may use all registers, NtContinue restores them */
        if ((UserXState != NULL) &&
            NT_SUCCESS(PspStoreUserXState(UserXState, XStateLength)))
        {
            UserStack->Context.ContextFlags |= CONTEXT_XSTATE;
            UserStack->ContextEx.XState.Offset =
                (LONG)((ULONG_PTR)UserXState - (ULONG_PTR)&UserStack->ContextEx);
            UserStack->ContextEx.XState.Length = XStateLength;
            UserStack->ContextEx.All.Length =
                sizeof(CONTEXT) + UserStack->ContextEx.XState.Offset + XStateLength;
        }

        /* Setup the machine frame */
        UserStack->MachineFrame.Rip = Context->Rip;
        UserStack->MachineFrame.SegCs = Context->SegCs;
        UserStack->MachineFrame.EFlags = Context->EFlags;
        UserStack->MachineFrame.Rsp = Context->Rsp;
        UserStack->MachineFrame.SegSs = Context->SegSs;
    }
    _SEH2_EXCEPT((LocalExceptRecord = *_SEH2_GetExceptionInformation()->ExceptionRecord),
                 EXCEPTION_EXECUTE_HANDLER)
    {
        // FIXME: handle stack overflow

        /* Nothing we can do here */
        return FALSE;
    }
    _SEH2_END;

    /* Now set the two params for the user-mode dispatcher */
    TrapFrame->Rcx = (ULONG64)&UserStack->ExceptionRecord;
    TrapFrame->Rdx = (ULONG64)&UserStack->Context;

    /* Set new Stack Pointer */
    TrapFrame->Rsp = UserRsp;

    /* Force correct segments */
    TrapFrame->SegCs = KGDT64_R3_CODE | RPL_MASK;
    TrapFrame->SegDs = KGDT64_R3_DATA | RPL_MASK;
    TrapFrame->SegEs = KGDT64_R3_DATA | RPL_MASK;
    TrapFrame->SegFs = KGDT64_R3_CMTEB | RPL_MASK;
    TrapFrame->SegGs = KGDT64_R3_DATA | RPL_MASK;
    TrapFrame->SegSs = KGDT64_R3_DATA | RPL_MASK;

    /* Set RIP to the User-mode Dispatcher */
    TrapFrame->Rip = (ULONG64)KeUserExceptionDispatcher;

    /*
     * The dispatcher must not inherit a live trap flag: TF can be armed on
     * this thread at any time via SetThreadContext (debuggers, cygwin signal
     * delivery), including while this dispatch is being prepared. Single-
     * stepping KiUserExceptionDispatcher itself would raise nested traps on
     * its first instruction. The interrupted EFlags are preserved in the
     * user-stack context and restored by NtContinue.
     */
    TrapFrame->EFlags &= ~EFLAGS_TF_MASK;

    /* Exit to usermode */
    return TRUE;
}

static
VOID
KiPageInDirectory(PVOID ImageBase, USHORT Directory)
{
    volatile CHAR *Pointer;
    ULONG Size;

   /* Get a pointer to the debug directory */
    Pointer = RtlImageDirectoryEntryToData(ImageBase, 1, Directory, &Size);
    if (!Pointer) return;

    /* Loop all pages */
    while ((LONG)Size > 0)
    {
        /* Touch it, to page it in */
        (void)*Pointer;
        Pointer += PAGE_SIZE;
        Size -= PAGE_SIZE;
    }
}

VOID
KiPrepareUserDebugData(void)
{
    PLDR_DATA_TABLE_ENTRY LdrEntry;
    PPEB_LDR_DATA PebLdr;
    PLIST_ENTRY ListEntry;
    PTEB Teb;

    /* Get the Teb for this process */
    Teb = KeGetCurrentThread()->Teb;
    if (!Teb) return;

    _SEH2_TRY
    {
        /* Get a pointer to the loader data */
        PebLdr = Teb->ProcessEnvironmentBlock->Ldr;
        if (!PebLdr) _SEH2_LEAVE;

        /* Now loop all entries in the module list */
        for (ListEntry = PebLdr->InLoadOrderModuleList.Flink;
             ListEntry != &PebLdr->InLoadOrderModuleList;
             ListEntry = ListEntry->Flink)
        {
            /* Get the loader entry */
            LdrEntry = CONTAINING_RECORD(ListEntry,
                                         LDR_DATA_TABLE_ENTRY,
                                         InLoadOrderLinks);

            KiPageInDirectory((PVOID)LdrEntry->DllBase,
                              IMAGE_DIRECTORY_ENTRY_DEBUG);

            KiPageInDirectory((PVOID)LdrEntry->DllBase,
                              IMAGE_DIRECTORY_ENTRY_EXCEPTION);
        }

    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
    }
    _SEH2_END;
}

VOID
NTAPI
KiDispatchException(IN PEXCEPTION_RECORD ExceptionRecord,
                    IN PKEXCEPTION_FRAME ExceptionFrame,
                    IN PKTRAP_FRAME TrapFrame,
                    IN KPROCESSOR_MODE PreviousMode,
                    IN BOOLEAN FirstChance)
{
    CONTEXT Context;

    /* Increase number of Exception Dispatches */
    KeGetCurrentPrcb()->KeExceptionDispatchCount++;

    /* User-mode exceptions are dispatched with interrupts enabled: forwarding
       them to a debugger or to the exception port waits, and so does
       terminating the process. */
    ASSERT((PreviousMode == KernelMode) ||
           (__readeflags() & EFLAGS_INTERRUPT_MASK));

    /*
     * A user trap frame may legitimately carry TF for user-mode single-step
     * delivery. Do not let that live processor flag single-step kernel helper
     * code while preparing and dispatching the user exception.
     */
    if ((PreviousMode == UserMode) && (TrapFrame->EFlags & EFLAGS_TF_MASK))
    {
        __writeeflags(__readeflags() & ~EFLAGS_TF_MASK);
    }

    /* Zero out the context to avoid leaking kernel stack memor to user mode */
    RtlZeroMemory(&Context, sizeof(Context));

    /* Set the context flags */
    Context.ContextFlags = CONTEXT_ALL;

    /* Get the Context from the trap and exception frame */
    KeTrapFrameToContext(TrapFrame, ExceptionFrame, &Context);

    /* Look at our exception code */
    switch (ExceptionRecord->ExceptionCode)
    {
        /* Breakpoint */
        case STATUS_BREAKPOINT:

            /* Decrement RIP by one */
            Context.Rip--;
            break;

        /* Internal exception */
        case KI_EXCEPTION_ACCESS_VIOLATION:

            /* Set correct code */
            ExceptionRecord->ExceptionCode = STATUS_ACCESS_VIOLATION;
            if (PreviousMode == UserMode)
            {
                /* FIXME: Handle no execute */
            }
            break;
    }

    /* Handle kernel-mode first, it's simpler */
    if (PreviousMode == KernelMode)
    {
        /* Check if this is a first-chance exception */
        if (FirstChance)
        {
#if DBG
            /* Report first-chance kernel-mode access violations with the APC
               state at fault time: an AV whose SEH handler sits above a
               KeEnterCriticalRegion unwinds past the matching leave and leaks
               the critical region (caught later by KiReportApcStateLeak). */
            if (ExceptionRecord->ExceptionCode == STATUS_ACCESS_VIOLATION)
            {
                static LONG KiKmAvReports = 0;
                PKTHREAD Thread = KeGetCurrentThread();
                if (InterlockedIncrement(&KiKmAvReports) <= 32)
                {
                    DbgPrint("KM AV: Rip=%p Va=%p Write=%Ix "
                             "CombinedApcDisable=0x%x ApcStateIndex=%u Process=%s\n",
                             (PVOID)TrapFrame->Rip,
                             (PVOID)ExceptionRecord->ExceptionInformation[1],
                             ExceptionRecord->ExceptionInformation[0],
                             Thread->CombinedApcDisable,
                             Thread->ApcStateIndex,
                             PsGetCurrentProcess()->ImageFileName);
                }
            }
#endif
            /* Break into the debugger for the first time */
            if (KiDebugRoutine(TrapFrame,
                               ExceptionFrame,
                               ExceptionRecord,
                               &Context,
                               PreviousMode,
                               FALSE))
            {
                /* Exception was handled */
                goto Handled;
            }

            /* If the Debugger couldn't handle it, dispatch the exception */
            if (RtlDispatchException(ExceptionRecord, &Context)) goto Handled;
        }

        /* This is a second-chance exception, only for the debugger */
        if (KiDebugRoutine(TrapFrame,
                           ExceptionFrame,
                           ExceptionRecord,
                           &Context,
                           PreviousMode,
                           TRUE))
        {
            /* Exception was handled */
            goto Handled;
        }

        /* Third strike; you're out */
        KeBugCheckEx(KMODE_EXCEPTION_NOT_HANDLED,
                     ExceptionRecord->ExceptionCode,
                     (ULONG_PTR)ExceptionRecord->ExceptionAddress,
                     (ULONG_PTR)TrapFrame,
                     0);
    }
    else
    {
        /* A pico provider handles the user faults of its threads */
        if (PspPicoDispatchException(ExceptionRecord, ExceptionFrame, TrapFrame))
        {
            return;
        }

        /* __fastfail (int 29h) ends the process here */
        KiHandleUserFastFail(ExceptionRecord);

        /* User mode exception, was it first-chance? */
        if (FirstChance)
        {
            /*
             * Break into the kernel debugger unless a user mode debugger
             * is present or user mode exceptions are ignored, except if this
             * is a debug service which we must always pass to KD
             */
            if ((!(PsGetCurrentProcess()->DebugPort) &&
                 !(KdIgnoreUmExceptions)) ||
                 (KdIsThisAKdTrap(ExceptionRecord, &Context, PreviousMode)))
            {
                /* Make sure the debugger can access debug directories */
                KiPrepareUserDebugData();

                /* Call the kernel debugger */
                if (KiDebugRoutine(TrapFrame,
                                   ExceptionFrame,
                                   ExceptionRecord,
                                   &Context,
                                   PreviousMode,
                                   FALSE))
                {
                    /* Exception was handled */
                    goto Handled;
                }
            }

            /* Forward exception to user mode debugger */
            ASSERT(__readeflags() & EFLAGS_INTERRUPT_MASK);
            if (DbgkForwardException(ExceptionRecord, TRUE, FALSE)) return;

            /* Forward exception to user mode */
            if (KiDispatchExceptionToUser(TrapFrame, &Context, ExceptionRecord))
            {
                /* Success, the exception will be handled by KiUserExceptionDispatcher */
                return;
            }

            /* Failed to dispatch, fall through for second chance handling */
        }

        /* Try second chance */
        ASSERT(__readeflags() & EFLAGS_INTERRUPT_MASK);
        if (DbgkForwardException(ExceptionRecord, TRUE, TRUE))
        {
            /* Handled, get out */
            return;
        }
        else if (DbgkForwardException(ExceptionRecord, FALSE, TRUE))
        {
            /* Handled, get out */
            return;
        }

        /* 3rd strike, kill the process */
        DPRINT1("Kill %.16s, ExceptionCode: %lx, ExceptionAddress: %p, BaseAddress: %p\n",
                PsGetCurrentProcess()->ImageFileName,
                ExceptionRecord->ExceptionCode,
                ExceptionRecord->ExceptionAddress,
                PsGetCurrentProcess()->SectionBaseAddress);

        ZwTerminateProcess(NtCurrentProcess(), ExceptionRecord->ExceptionCode);
        KeBugCheckEx(KMODE_EXCEPTION_NOT_HANDLED,
                     ExceptionRecord->ExceptionCode,
                     (ULONG_PTR)ExceptionRecord->ExceptionAddress,
                     (ULONG_PTR)TrapFrame,
                     0);
    }

Handled:
    /* Convert the context back into Trap/Exception Frames */
    KeContextToTrapFrame(&Context,
                         ExceptionFrame,
                         TrapFrame,
                         Context.ContextFlags,
                         PreviousMode);
    return;
}

/*
 * 64-bit code finds the TEB by the GS base, which only the kernel can set. When
 * 32-bit code loads the GS register, even with the selector it had, the
 * processor replaces the base by the one of the descriptor, which is 0. The next
 * 64-bit code of the thread (a system call, the exception dispatcher) then
 * faults on its first access to the TEB: set the base again and go on.
 *
 * Called with interrupts disabled. Returns TRUE if the access is to be repeated.
 */
BOOLEAN
NTAPI
KiCheckForUserGsFault(
    _In_ PKTRAP_FRAME TrapFrame)
{
#ifdef BUILD_WOW64_ENABLED
    PKTHREAD Thread;

    if ((TrapFrame->SegCs != (KGDT64_R3_CODE | RPL_MASK)) ||
        (TrapFrame->FaultAddress >= sizeof(TEB)))
    {
        return FALSE;
    }

    Thread = KeGetCurrentThread();
    if ((Thread->Teb == NULL) ||
        (PsGetCurrentProcess()->Wow64Process == NULL) ||
        (__readmsr(MSR_GS_SWAP) == (ULONG64)Thread->Teb))
    {
        return FALSE;
    }

    __writemsr(MSR_GS_SWAP, (ULONG64)Thread->Teb);
    return TRUE;
#else
    return FALSE;
#endif
}

NTSTATUS
NTAPI
KeRaiseUserException(IN NTSTATUS ExceptionCode)
{
    UNIMPLEMENTED;
    return STATUS_UNSUCCESSFUL;
}


VOID
DECLSPEC_NORETURN
KiSystemFatalException(IN ULONG ExceptionCode,
                       IN PKTRAP_FRAME TrapFrame)
{
    /* Bugcheck the system */
    KeBugCheckWithTf(UNEXPECTED_KERNEL_MODE_TRAP,
                     ExceptionCode,
                     0,
                     0,
                     0,
                     TrapFrame);
}

VOID
NTAPI
DECLSPEC_NORETURN
KiSecurityCheckFailureBugCheck(
    _In_ PKTRAP_FRAME TrapFrame)
{
    EXCEPTION_RECORD ExceptionRecord;

    /* __fastfail in kernel mode */
    RtlZeroMemory(&ExceptionRecord, sizeof(ExceptionRecord));
    ExceptionRecord.ExceptionCode = STATUS_STACK_BUFFER_OVERRUN;
    ExceptionRecord.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    ExceptionRecord.ExceptionAddress = (PVOID)TrapFrame->Rip;
    ExceptionRecord.NumberParameters = 1;
    ExceptionRecord.ExceptionInformation[0] = TrapFrame->Rcx;

    KeBugCheckWithTf(KERNEL_SECURITY_CHECK_FAILURE,
                     TrapFrame->Rcx,
                     (ULONG_PTR)TrapFrame,
                     (ULONG_PTR)&ExceptionRecord,
                     0,
                     TrapFrame);
}

NTSTATUS
NTAPI
KiNpxNotAvailableFaultHandler(
    IN PKTRAP_FRAME TrapFrame)
{
    UNIMPLEMENTED;
    KeBugCheckWithTf(TRAP_CAUSE_UNKNOWN, 13, 0, 0, 1, TrapFrame);
    return -1;
}

static
BOOLEAN
KiIsPrivilegedInstruction(PUCHAR Ip, BOOLEAN Wow64)
{
    ULONG i;

    /* Handle prefixes */
    for (i = 0; i < 15; i++)
    {
        if (!Wow64)
        {
            /* Check for REX prefix */
            if ((Ip[0] >= 0x40) && (Ip[0] <= 0x4F))
            {
                Ip++;
                continue;
            }
        }

        switch (Ip[0])
        {
            /* Check prefixes */
            case 0x26: // ES
            case 0x2E: // CS / null
            case 0x36: // SS
            case 0x3E: // DS
            case 0x64: // FS
            case 0x65: // GS
            case 0x66: // OP
            case 0x67: // ADDR
            case 0xF0: // LOCK
            case 0xF2: // REP
            case 0xF3: // REP INS/OUTS
                Ip++;
                continue;
        }

        break;
    }

    if (i == 15)
    {
        /* Too many prefixes. Should only happen, when the code was concurrently modified. */
         return FALSE;
    }

    /* Windows' decode tables (KiOpOneByteTable, KiOpTwoByteTable): the
       entries handled by KiOp_Priv that apply to any fault (#GP or #UD) */
    switch (Ip[0])
    {
        case 0x6C: // INSB
        case 0x6D: // INSW / INSD
        case 0x6E: // OUTSB
        case 0x6F: // OUTSW / OUTSD
        case 0xE4: // IN AL, imm8
        case 0xE5: // IN AX / EAX, imm8
        case 0xE6: // OUT imm8, AL
        case 0xE7: // OUT imm8, AX / EAX
        case 0xEC: // IN AL, DX
        case 0xED: // IN AX / EAX, DX
        case 0xEE: // OUT DX, AL
        case 0xEF: // OUT DX, AX / EAX
        case 0xF4: // HLT
        case 0xFA: // CLI
        case 0xFB: // STI
            return TRUE;

        case 0x0F:
        {
            UCHAR Mod = Ip[2] >> 6;
            UCHAR Reg = (Ip[2] >> 3) & 0x7;
            UCHAR Rm = Ip[2] & 0x7;

            switch (Ip[1])
            {
                case 0x06: // CLTS
                case 0x07: // SYSRET
                case 0x08: // INVD
                case 0x09: // WBINVD
                case 0x20: // MOV CR, XXX
                case 0x21: // MOV DR, XXX
                case 0x22: // MOV XXX, CR
                case 0x23: // MOV YYY, DR
                case 0x30: // WRMSR
                case 0x31: // RDTSC (CR4.TSD)
                case 0x32: // RDMSR
                case 0x33: // RDPMC
                case 0x35: // SYSEXIT
                    return TRUE;

                case 0x00:
                    /* LLDT, LTR */
                    return (Reg == 2) || (Reg == 3);

                case 0x01:
                    /* LGDT, LIDT, INVLPG (memory forms), LMSW, SWAPGS */
                    if (((Reg == 2) || (Reg == 3) || (Reg == 7)) && (Mod != 3))
                        return TRUE;
                    if (Reg == 6)
                        return TRUE;
                    return (Reg == 7) && (Mod == 3) && (Rm == 0);
            }

            break;
        }
    }

    return FALSE;
}

static
NTSTATUS
KiGeneralProtectionFaultUserMode(
    _In_ PKTRAP_FRAME TrapFrame)
{
    BOOLEAN Wow64 = TrapFrame->SegCs == (KGDT64_R3_CMCODE | RPL_MASK);
    PUCHAR InstructionPointer;
    NTSTATUS Status;

    /* We need to decode the instruction at RIP */
    InstructionPointer = (PUCHAR)TrapFrame->Rip;

    _SEH2_TRY
    {
        /* Probe the instruction address */
        ProbeForRead(InstructionPointer, 64, 1);

        /* Check if it's a privileged instruction */
        if (KiIsPrivilegedInstruction(InstructionPointer, Wow64))
        {
            Status = STATUS_PRIVILEGED_INSTRUCTION;
        }
        else
        {
            Status = STATUS_ACCESS_VIOLATION;
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END

    return Status;
}

/*
 * #UD. Windows x64 decodes a user-mode #UD with the same tables as a #GP
 * (KiPreprocessFault -> KiOpDecode): a privileged instruction is reported as
 * one whichever fault it raised. LOCK HLT raises #UD (the CPU checks the LOCK
 * prefix first), and so does SYSEXIT in long mode on AMD. Anything else is an
 * illegal instruction.
 */
NTSTATUS
NTAPI
KiInvalidOpcodeFaultHandler(
    _In_ PKTRAP_FRAME TrapFrame)
{
    BOOLEAN Wow64 = TrapFrame->SegCs == (KGDT64_R3_CMCODE | RPL_MASK);
    PUCHAR Ip = (PUCHAR)TrapFrame->Rip;
    NTSTATUS Status = STATUS_ILLEGAL_INSTRUCTION;

    if (!(TrapFrame->SegCs & 3))
        return STATUS_ILLEGAL_INSTRUCTION;

    _SEH2_TRY
    {
        ProbeForRead(Ip, 64, 1);
        if (KiIsPrivilegedInstruction(Ip, Wow64))
            Status = STATUS_PRIVILEGED_INSTRUCTION;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = STATUS_ILLEGAL_INSTRUCTION;
    }
    _SEH2_END;

    return Status;
}

NTSTATUS
NTAPI
KiGeneralProtectionFaultHandler(
    IN PKTRAP_FRAME TrapFrame)
{
    PUCHAR Instructions;

    /* Check for user-mode GPF */
    if (TrapFrame->SegCs & 3)
    {
        return KiGeneralProtectionFaultUserMode(TrapFrame);
    }

    /* Check for lazy segment load */
    if (TrapFrame->SegDs != (KGDT64_R3_DATA | RPL_MASK))
    {
        /* Fix it */
        TrapFrame->SegDs = (KGDT64_R3_DATA | RPL_MASK);
        return STATUS_SUCCESS;
    }
    else if (TrapFrame->SegEs != (KGDT64_R3_DATA | RPL_MASK))
    {
        /* Fix it */
        TrapFrame->SegEs = (KGDT64_R3_DATA | RPL_MASK);
        return STATUS_SUCCESS;
    }

    /* Get Instruction Pointer */
    Instructions = (PUCHAR)TrapFrame->Rip;

    /* Check for IRET */
    if (Instructions[0] == 0x48 && Instructions[1] == 0xCF)
    {
        /* Not implemented */
        UNIMPLEMENTED;
        ASSERT(FALSE);
    }

    /* Check for RDMSR/WRMSR */
    if ((Instructions[0] == 0xF) &&            // 2-byte opcode
        ((Instructions[1] == 0x30) ||        // RDMSR
         (Instructions[1] == 0x32)))         // WRMSR
    {
        /* Unknown CPU MSR, so raise an access violation */
        return STATUS_ACCESS_VIOLATION;
    }

    /* Any other kernel-mode #GP is, in practice, a bad memory reference - most
     * often a non-canonical address from dereferencing a corrupt or
     * out-of-range pointer.  Kernel routines that touch user-supplied or
     * pageable data wrap those accesses in __try/__except expecting to recover
     * exactly as they would from a page fault (KiPrepareUserDebugData walking
     * the user loader module list, the various probe/capture helpers, ...).
     * Report it to the faulting code as an access violation - the trap stub
     * dispatches that through the SEH frames - instead of bugchecking here.  A
     * genuinely unguarded fault still ends in KMODE_EXCEPTION_NOT_HANDLED via
     * the normal second-chance dispatch path. */
    return STATUS_ACCESS_VIOLATION;
}

NTSTATUS
NTAPI
KiStackFaultHandler(
    _In_ PKTRAP_FRAME TrapFrame)
{
    /* A #SS raised in user mode is nothing more than a bad stack reference:
     * the effective address of an SS-relative operand was non-canonical or
     * outside the segment limit, which is what a corrupt RSP/RBP produces.
     * That is an ordinary programming error in the faulting thread, not a
     * kernel problem, so report it to the thread as an access violation the
     * way Windows does instead of taking the whole system down with it. */
    if (TrapFrame->SegCs & 3)
    {
        return STATUS_ACCESS_VIOLATION;
    }

    /* A kernel-mode stack fault means our own stack pointer is unusable, so
     * there is nothing left to unwind onto. This one really is fatal. */
    KiSystemFatalException(EXCEPTION_STACK_FAULT, TrapFrame);
}

extern PVOID KeUserPopEntrySListFault;
extern PVOID KeUserPopEntrySListResume;
VOID NTAPI ExpInterlockedPopEntrySListFault(VOID);
VOID NTAPI ExpInterlockedPopEntrySListResume(VOID);
VOID NTAPI ExpInterlockedPopEntrySListFault8(VOID);
VOID NTAPI ExpInterlockedPopEntrySListResume8(VOID);

/*
 * RtlInterlockedPopEntrySList reads the Next pointer of the first entry without
 * owning it. Another processor may pop the entry and free its memory before
 * that, and then the read faults. Restart the operation in this case. This can
 * happen at DISPATCH_LEVEL, where a page fault is fatal otherwise.
 *
 * The header has changed if that is what happened. An unchanged header means
 * that the entry is still on the list. Then it is either paged out or a bad
 * pointer, and the memory manager deals with it.
 */
BOOLEAN
NTAPI
KiCheckForSListFault(
    _Inout_ PKTRAP_FRAME TrapFrame)
{
    volatile SLIST_HEADER *ListHead;
    ULONG64 Alignment, Region, Resume;

    /* In the 16 byte variant r8 is the list head, rdx:rax the header as read */
    ListHead = (volatile SLIST_HEADER *)TrapFrame->R8;

    if (TrapFrame->SegCs & MODE_MASK)
    {
        if ((KeUserPopEntrySListFault == NULL) ||
            (TrapFrame->Rip != (ULONG64)KeUserPopEntrySListFault))
        {
            return FALSE;
        }

        _SEH2_TRY
        {
            ProbeForRead((PVOID)ListHead, sizeof(*ListHead), sizeof(ULONG64));
            Region = ListHead->Region;
            Alignment = ListHead->Alignment;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return FALSE);
        }
        _SEH2_END;
        Resume = (ULONG64)KeUserPopEntrySListResume;
    }
    else if (TrapFrame->Rip == (ULONG64)ExpInterlockedPopEntrySListFault8)
    {
        /* Processors without cmpxchg16b: rcx is the list head, rax the header */
        Alignment = ((volatile SLIST_HEADER *)TrapFrame->Rcx)->Alignment;
        Region = TrapFrame->Rdx;
        Resume = (ULONG64)ExpInterlockedPopEntrySListResume8;
    }
    else
    {
        if (TrapFrame->Rip != (ULONG64)ExpInterlockedPopEntrySListFault)
            return FALSE;

        Region = ListHead->Region;
        Alignment = ListHead->Alignment;
        Resume = (ULONG64)ExpInterlockedPopEntrySListResume;
    }

    if ((Alignment == TrapFrame->Rax) && (Region == TrapFrame->Rdx))
        return FALSE;

    /* The code at the resume label expects the header in rdx:rax */
    TrapFrame->Rax = Alignment;
    TrapFrame->Rdx = Region;
    TrapFrame->Rip = Resume;
    KeGetCurrentThread()->SListFaultCount++;
    return TRUE;
}

/*
 * The page fault handler could not resolve a fault at the current IRQL
 * (a not-present page touched above APC_LEVEL). Nothing can wait or take
 * the memory manager's locks here, so stop the system the way Windows does.
 */
DECLSPEC_NORETURN
VOID
NTAPI
KiPageFaultIrqlNotLessOrEqual(
    _In_ PKTRAP_FRAME TrapFrame)
{
    ULONG Access;

    /* Bit 0: write, bit 3: execute */
    Access = (TrapFrame->ErrorCode >> 1) & 1;
    if (TrapFrame->ErrorCode & 0x10)
        Access |= 8;

    KeBugCheckWithTf(IRQL_NOT_LESS_OR_EQUAL,
                     TrapFrame->FaultAddress,
                     KeGetCurrentIrql(),
                     Access,
                     TrapFrame->Rip,
                     TrapFrame);
}

/*
 * x87 floating point error (#MF). The faulting state is still live in the
 * FPU, as nothing saves it before the trap. Classify the first unmasked
 * pending exception like the i386 NPX handler does; the status word keeps
 * the pending bits, so the handler sees them in its CONTEXT.
 */
NTSTATUS
NTAPI
KiFloatingErrorFaultHandler(
    IN PKTRAP_FRAME TrapFrame)
{
    DECLSPEC_ALIGN(16) XMM_SAVE_AREA32 Live;
    ULONG Error;

    _fxsave(&Live);

    /* The exceptions the control word does not mask */
    Error = Live.StatusWord & ~Live.ControlWord &
            (FSW_INVALID_OPERATION | FSW_DENORMAL | FSW_ZERO_DIVIDE |
             FSW_OVERFLOW | FSW_UNDERFLOW | FSW_PRECISION);

    if (Error & FSW_INVALID_OPERATION)
    {
        /* A stack fault sets the invalid operation bit too */
        return (Live.StatusWord & FSW_STACK_FAULT) ? STATUS_FLOAT_STACK_CHECK :
                                                     STATUS_FLOAT_INVALID_OPERATION;
    }
    if (Error & FSW_ZERO_DIVIDE)
        return STATUS_FLOAT_DIVIDE_BY_ZERO;
    if (Error & FSW_DENORMAL)
        return STATUS_FLOAT_INVALID_OPERATION;
    if (Error & FSW_OVERFLOW)
        return STATUS_FLOAT_OVERFLOW;
    if (Error & FSW_UNDERFLOW)
        return STATUS_FLOAT_UNDERFLOW;
    if (Error & FSW_PRECISION)
        return STATUS_FLOAT_INEXACT_RESULT;

    /* A #MF with no unmasked exception pending */
    KeBugCheckWithTf(TRAP_CAUSE_UNKNOWN, 1, Live.StatusWord, 0, 0, TrapFrame);
}

NTSTATUS
NTAPI
KiXmmExceptionHandler(
    IN PKTRAP_FRAME TrapFrame)
{
    ULONG ExceptionCode;

    if ((TrapFrame->MxCsr & _MM_EXCEPT_INVALID) &&
        !(TrapFrame->MxCsr & _MM_MASK_INVALID))
    {
        /* Invalid operation */
        ExceptionCode = STATUS_FLOAT_INVALID_OPERATION;
    }
    else if ((TrapFrame->MxCsr & _MM_EXCEPT_DENORM) &&
             !(TrapFrame->MxCsr & _MM_MASK_DENORM))
    {
        /* Denormalized operand. Yes, this is what Windows returns. */
        ExceptionCode = STATUS_FLOAT_INVALID_OPERATION;
    }
    else if ((TrapFrame->MxCsr & _MM_EXCEPT_DIV_ZERO) &&
             !(TrapFrame->MxCsr & _MM_MASK_DIV_ZERO))
    {
        /* Divide by zero */
        ExceptionCode = STATUS_FLOAT_DIVIDE_BY_ZERO;
    }
    else if ((TrapFrame->MxCsr & _MM_EXCEPT_OVERFLOW) &&
             !(TrapFrame->MxCsr & _MM_MASK_OVERFLOW))
    {
        /* Overflow */
        ExceptionCode = STATUS_FLOAT_OVERFLOW;
    }
    else if ((TrapFrame->MxCsr & _MM_EXCEPT_UNDERFLOW) &&
             !(TrapFrame->MxCsr & _MM_MASK_UNDERFLOW))
    {
        /* Underflow */
        ExceptionCode = STATUS_FLOAT_UNDERFLOW;
    }
    else if ((TrapFrame->MxCsr & _MM_EXCEPT_INEXACT) &&
             !(TrapFrame->MxCsr & _MM_MASK_INEXACT))
    {
        /* Precision */
        ExceptionCode = STATUS_FLOAT_INEXACT_RESULT;
    }
    else
    {
        /* Should not happen */
        ASSERT(FALSE);
    }

    /* 32-bit code gets the code a 32-bit system has for all of them */
    if (TrapFrame->SegCs == (KGDT64_R3_CMCODE | RPL_MASK))
        ExceptionCode = STATUS_FLOAT_MULTIPLE_TRAPS;

    return ExceptionCode;
}
