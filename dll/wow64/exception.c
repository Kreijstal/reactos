/*
 * Wine WOW64 ReactOS port 
 *
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         wow64.dll
 * FILE:            dll/wow64/exception.c
 * PROGRAMMER:      Marcin Jabłoński
 */

#include "ros_wow64_private.h"

LONG
Wow64UnhandledExceptionHandler(IN PEXCEPTION_POINTERS ExceptionInfo);

/*
 * The 32-bit RtlInterlockedPopEntrySList reads the Next pointer of the first
 * entry without owning it. If another thread has popped the entry and freed its
 * memory before that, the read faults, and the operation has to be restarted.
 * The kernel does this for native code, but it does not know the 32-bit ntdll.
 *
 * The header has changed if that is what happened. An unchanged header means
 * that the entry is a bad pointer, and the program must know.
 */
static
VOID
Wow64RestartPopEntrySList(
    _In_ PCONTEXT Context,
    _In_ PEXCEPTION_RECORD ExceptionRecord)
{
    ULONG Header[2];

    if ((ExceptionRecord->ExceptionCode != STATUS_ACCESS_VIOLATION) ||
        (NtDll32PopEntrySListFault == NULL) ||
        (Context->Rip != (ULONG_PTR)NtDll32PopEntrySListFault))
    {
        return;
    }

    /* ebp is the list head, edx:eax the header as read */
    if (!NT_SUCCESS(NtReadVirtualMemory(NtCurrentProcess(),
                                        UlongToPtr((ULONG)Context->Rbp),
                                        Header,
                                        sizeof(Header),
                                        NULL)) ||
        ((Header[0] == (ULONG)Context->Rax) && (Header[1] == (ULONG)Context->Rdx)))
    {
        return;
    }

    /* The code at the resume label reads the header again */
    Context->Rip = (ULONG_PTR)NtDll32PopEntrySListResume;
    NtContinue(Context, FALSE);
}

BOOLEAN
Wow64PassExceptionToGuest(IN PCONTEXT Context,
                          IN PEXCEPTION_RECORD ExceptionRecord)
{
    EXCEPTION_POINTERS exceptionInfo;

    Wow64RestartPopEntrySList(Context, ExceptionRecord);

    exceptionInfo.ContextRecord = Context;
    exceptionInfo.ExceptionRecord = ExceptionRecord;
    
    Wow64UnhandledExceptionHandler(&exceptionInfo);
    
    ASSERT(FALSE);
    return FALSE;
}

NTSTATUS
WINAPI
wow64_NtRaiseException(UINT* pArgs)
{
    PEXCEPTION_RECORD32 pRecord32 = get_ptr(&pArgs);
    PI386_CONTEXT pContext32 = get_ptr(&pArgs);
    BOOLEAN FirstChance = get_ulong(&pArgs);
    EXCEPTION_RECORD Record;
    CONTEXT Context;
    ULONG i;

    Record.ExceptionCode = pRecord32->ExceptionCode;
    Record.ExceptionFlags = pRecord32->ExceptionFlags;
    Record.ExceptionRecord = UlongToPtr(pRecord32->ExceptionRecord);
    Record.ExceptionAddress = UlongToPtr(pRecord32->ExceptionAddress);
    Record.NumberParameters = pRecord32->NumberParameters;
    for (i = 0; i < EXCEPTION_MAXIMUM_PARAMETERS; i++)
    {
        Record.ExceptionInformation[i] = pRecord32->ExceptionInformation[i];
    }

    /* The guest context goes to the kernel as a compatibility-mode (CS 0x23)
       context, the same shape a fault taken in 32-bit code has: the kernel
       reports the exception to the debugger, then hands it to the native
       KiUserExceptionDispatcher, which passes it on to the guest's
       KiUserExceptionDispatcher (LdrpTryWow64Exception). A second chance
       (raised by the guest dispatcher when no 32-bit handler took it) goes
       to the debugger and the exception port, as for a native process. */
    Wow64CopyContext32To64(&Context, pContext32);

    if (!FirstChance)
    {
        DPRINT1("WOW64: unhandled 32-bit exception %08lx at %08lx\n",
                pRecord32->ExceptionCode, pRecord32->ExceptionAddress);
    }

    return NtRaiseException(&Record, &Context, FirstChance);
}

LONG
Wow64UnhandledExceptionHandler(IN PEXCEPTION_POINTERS ExceptionInfo)
{
    /* The frame of the 32-bit KiUserExceptionDispatcher */
    struct
    {
        ULONG ExceptionRecord;
        ULONG ContextRecord;
        EXCEPTION_RECORD32 Record32;
        I386_CONTEXT Context32;
    } *Frame;
    ULONG i;
    PCONTEXT pContext;
    PEXCEPTION_RECORD pRecord;
    
    pRecord = ExceptionInfo->ExceptionRecord;
    pContext = ExceptionInfo->ContextRecord;

    /* The 32-bit handlers run on the 32-bit stack, below the code that failed */
    Frame = UlongToPtr(((ULONG)pContext->Rsp - sizeof(*Frame)) & ~15);

    Frame->Record32.ExceptionCode = pRecord->ExceptionCode;
    Frame->Record32.ExceptionFlags = pRecord->ExceptionFlags;
    Frame->Record32.ExceptionRecord = PtrToUlong(pRecord->ExceptionRecord);
    Frame->Record32.ExceptionAddress = PtrToUlong(pRecord->ExceptionAddress);
    Frame->Record32.NumberParameters = pRecord->NumberParameters;
        
    for (i = 0; i < Frame->Record32.NumberParameters; i++)
    {
        Frame->Record32.ExceptionInformation[i] = pRecord->ExceptionInformation[i];
    }
    
    Wow64CopyContext64To32(&Frame->Context32, pContext);

    Frame->ExceptionRecord = PtrToUlong(&Frame->Record32);
    Frame->ContextRecord = PtrToUlong(&Frame->Context32);

    Wow64JumpTo32(PtrToUlong(NtDll32KiUserExceptionDispatcher), PtrToUlong(Frame));

    return EXCEPTION_EXECUTE_HANDLER;
}
