#include <asm.inc>

.code64

PUBLIC __readfsdword
__readfsdword:
    mov eax, fs:[rcx]
    ret

/*
 * A WoW64 thread has two stacks, as on Windows: 32-bit code runs on the one the
 * thread was created with, 64-bit code on another one (Wow64InitThread). While
 * 32-bit code runs, the CPU area of the thread (WOW64_CPU_AREA) keeps where the
 * 64-bit stack goes on: ReturnFrame. While 64-bit code runs, Context.Esp is
 * where the 32-bit one does.
 *
 * No register does for this: an exception which the 32-bit code handles goes
 * through 64-bit code, and the context it goes on with has no r8-r15.
 */
#define CPU_AREA_ESP          (4 + HEX(C4))
#define CPU_AREA_RETURN_FRAME HEX(2D0)
#define CPU_AREA_FAR_JUMP     HEX(2D8)

/* Reg = the CPU area: TlsSlots[WOW64_TLS_CPURESERVED] of the native TEB */
MACRO(GET_CPU_AREA, Reg)
    mov &Reg, qword ptr gs:[HEX(30)]
    mov &Reg, qword ptr [&Reg + HEX(1480) + 8]
ENDM

/*
 * VOID Wow64SwitchStack(PVOID Stack, VOID (*Function)(PVOID), PVOID Parameter)
 *
 * Calls a function that does not return on another stack.
 */
PUBLIC Wow64SwitchStack
Wow64SwitchStack:
    mov rsp, rcx
    and rsp, -16
    sub rsp, 32
    xor ebp, ebp
    mov rcx, r8
    call rdx
    int 3

/*
 * VOID Wow64JumpTo32(ULONG Eip, ULONG Esp)
 *
 * Goes on in 32-bit code and gives up the 64-bit frames below ReturnFrame.
 */
PUBLIC Wow64JumpTo32
Wow64JumpTo32:
    GET_CPU_AREA r11
    mov dword ptr [r11 + CPU_AREA_FAR_JUMP], ecx
    mov dword ptr [r11 + CPU_AREA_FAR_JUMP + 4], HEX(23)
    cld
    mov esp, edx
    .byte HEX(41), HEX(0FF), HEX(0AB)   /* jmp fword ptr [r11 + CPU_AREA_FAR_JUMP] */
    .long CPU_AREA_FAR_JUMP

PUBLIC SetupFs
SetupFs:
    mov fs, rcx
    ret

/*
 * ULONG Wow64CallFunction32(ULONG Function, PULONG Arguments, ULONG Count)
 *
 * Calls 32-bit code that returns normally (LdrInitializeThunk, an APC routine),
 * on the 32-bit stack of the thread. The 32-bit code clobbers rbx/rbp/rsi/rdi
 * (their upper halves too) and xmm6/xmm7, and r12-r15 when it handles an
 * exception.
 */
PUBLIC Wow64CallFunction32
Wow64CallFunction32:
    push rbp
    push rbx
    push rsi
    push rdi
    push r12
    push r13
    push r14
    push r15
    sub rsp, 40
    movdqu [rsp], xmm6
    movdqu [rsp + 16], xmm7
    GET_CPU_AREA r11
    mov r10, qword ptr [r11 + CPU_AREA_RETURN_FRAME]
    mov qword ptr [rsp + 32], r10
    mov qword ptr [r11 + CPU_AREA_RETURN_FRAME], rsp

    /* Copy the arguments to a 16-byte aligned frame on the 32-bit stack */
    mov eax, ecx
    mov ecx, r8d
    shl ecx, 2
    mov r10d, dword ptr [r11 + CPU_AREA_ESP]
    sub r10d, ecx
    and r10d, -16
    mov rsi, rdx
    mov edi, r10d
    cld
    rep movsb

    /* The 32-bit return address */
    sub r10d, 4
    lea rcx, [rip + Wow64CallFunction32Return32]
    mov dword ptr [r10], ecx

    /* What these hold while 32-bit code runs, as on Windows */
    mov r12, qword ptr gs:[HEX(30)]     /* native TEB */
    mov r13, r11
    mov r14, rsp
    mov r15, rsp

    mov ecx, eax
    mov edx, r10d
    jmp Wow64JumpTo32

Wow64CallFunction32Return32:
    /* 32-bit (CS=0x23): eax = return value */
    .byte HEX(6A), HEX(33)              /* push 0x33 */
    .byte HEX(0E8), 0, 0, 0, 0          /* call $+5 */
Wow64CallFunction32Fixup:
    .byte HEX(81), HEX(04), HEX(24)     /* add dword ptr [esp], (Return64 - Fixup) */
    .long Wow64CallFunction32Return64 - Wow64CallFunction32Fixup
    .byte HEX(0CB)                      /* retf -> CS=0x33 */

Wow64CallFunction32Return64:
    /* eax = the return value */
    GET_CPU_AREA r11
    mov rsp, qword ptr [r11 + CPU_AREA_RETURN_FRAME]
    mov r10, qword ptr [rsp + 32]
    mov qword ptr [r11 + CPU_AREA_RETURN_FRAME], r10
    movdqu xmm6, [rsp]
    movdqu xmm7, [rsp + 16]
    add rsp, 40
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    pop rbp
    ret

/*
 * KiWow64SystemCall32 - 32-bit -> 64-bit system-call thunk ("heaven's gate").
 *
 * The 32-bit guest ntdll syscall stub (built with BUILD_WOW6432) does:
 *     mov eax, ServiceNumber
 *     lea edx, [esp+4]            ; edx -> argument array
 *     call dword ptr fs:[0C0h]    ; fs:[0C0h] = TEB32->WOW32Reserved = this thunk
 *     ret  N
 * On entry we are in compat mode (CS=0x23) with eax=ServiceNumber, edx=pArgs and
 * the guest near-call return address on top of the 32-bit stack.  We far-jump up
 * into 64-bit mode, dispatch through Wow64SystemServiceEx(ServiceNumber, pArgs),
 * on the 64-bit stack, and go on in compat mode behind the call with the NTSTATUS in
 * eax. Nothing below the 32-bit stack pointer is needed after that: it belongs to
 * whoever changes the context of this thread meanwhile.  wow64.dll is mapped below 4 GB, so the 64-bit landing pad and the
 * 32-bit re-entry stub are reachable through 32-bit far-return offsets.
 */
EXTERN Wow64SystemServiceEx:PROC

PUBLIC KiWow64SystemCall32
KiWow64SystemCall32:
    /* 32-bit (CS=0x23): eax=ServiceNumber, edx=pArgs, [esp]=guest return addr */
    .byte HEX(6A), HEX(33)              /* push 0x33  (long-mode code selector) */
    .byte HEX(0E8), 0, 0, 0, 0          /* call $+5 -> push EIP of next insn */
KiWow64ScFixup:
    .byte HEX(81), HEX(04), HEX(24)     /* add dword ptr [esp], (land64 - here) */
    .long KiWow64ScLand64 - KiWow64ScFixup
    .byte HEX(0CB)                      /* retf -> CS=0x33, RIP=KiWow64ScLand64 */
KiWow64ScLand64:
    /* 64-bit (CS=0x33): rax=ServiceNumber, rdx=pArgs, rsp=&(guest return addr) */
    mov r10, rsp                        /* original 32-bit stack pointer (scratch) */

    /*
     * Record the 32-bit state in the thread's CPU area (WOW64_CPU_AREA,
     * TEB->TlsSlots[WOW64_TLS_CPURESERVED]): while the call runs, that is the
     * context GetThreadContext reports, as on Windows. Eip/Esp are those after
     * the guest's return: the system call stub in ntdll.
     */
    GET_CPU_AREA r11
    mov rsp, qword ptr [r11 + CPU_AREA_RETURN_FRAME]    /* the 64-bit stack */
    mov dword ptr [r11 + 4 + HEX(9C)], edi
    mov dword ptr [r11 + 4 + HEX(A0)], esi
    mov dword ptr [r11 + 4 + HEX(A4)], ebx
    mov dword ptr [r11 + 4 + HEX(A8)], edx
    mov dword ptr [r11 + 4 + HEX(AC)], ecx
    mov dword ptr [r11 + 4 + HEX(B0)], eax
    mov dword ptr [r11 + 4 + HEX(B4)], ebp
    mov r9d, dword ptr [r10]
    mov dword ptr [r11 + 4 + HEX(B8)], r9d      /* Eip */
    lea r9d, [r10 + 4]
    mov dword ptr [r11 + 4 + HEX(C4)], r9d      /* Esp */
    pushfq
    pop r9
    mov dword ptr [r11 + 4 + HEX(C0)], r9d      /* EFlags */
    mov dword ptr [r11 + 4 + HEX(BC)], HEX(23)  /* SegCs */
    mov dword ptr [r11 + 4 + HEX(C8)], HEX(2B)  /* SegSs */
    mov dword ptr [r11 + 4 + HEX(98)], HEX(2B)  /* SegDs */
    mov dword ptr [r11 + 4 + HEX(94)], HEX(2B)  /* SegEs */
    mov dword ptr [r11 + 4 + HEX(90)], HEX(53)  /* SegFs */
    mov dword ptr [r11 + 4 + HEX(8C)], HEX(2B)  /* SegGs */
    /* CONTEXT_i386 | CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS */
    mov dword ptr [r11 + 4], HEX(10007)
    mov ecx, eax                        /* rcx = ServiceNumber (zero-extended) */
    sub rsp, 48                         /* 32 home/shadow + 16 for our own save slots;
                                           ReturnFrame is 16-byte aligned */
    mov r9d, dword ptr [r10]
    mov dword ptr [rsp + 32], r9d       /* where the 32-bit code goes on: Eip */
    add r10d, 4
    mov dword ptr [rsp + 40], r10d      /* ... and Esp */
    call Wow64SystemServiceEx           /* eax = NTSTATUS */

    /*
     * A context set for this thread while it was in the call (SetThreadContext,
     * the kernel's ThreadWow64Context) is in the CPU area with
     * WOW64_CPURESERVED_FLAG_RESET_STATE: go on with that instead, as on
     * Windows.
     */
    GET_CPU_AREA r11
    test word ptr [r11], 1              /* Flags & RESET_STATE */
    jnz KiWow64ScReset
    mov ecx, dword ptr [rsp + 32]
    mov edx, dword ptr [rsp + 40]
    jmp Wow64JumpTo32

KiWow64ScReset:
    /* 64-bit, r11 = the CPU area */
    test word ptr [r11], 2              /* were the integer registers set? */
    jnz KiWow64ScResetEax
    mov dword ptr [r11 + 4 + HEX(B0)], eax      /* no: Eax is the result of the call */
KiWow64ScResetEax:
    and word ptr [r11], HEX(0FFFC)
    test dword ptr [r11 + 4], HEX(20)   /* CONTEXT_EXTENDED_REGISTERS */
    jz KiWow64ScResetInteger
    and dword ptr [r11 + 4], HEX(0FFFFFFDF)
    fxrstor [r11 + 4 + HEX(CC)]         /* ExtendedRegisters, 16-byte aligned */
KiWow64ScResetInteger:
    /* iretq frame into 32-bit code at the new Eip/Esp/EFlags */
    push HEX(2B)                        /* SS */
    mov eax, dword ptr [r11 + 4 + HEX(C4)]
    push rax                            /* Esp */
    mov eax, dword ptr [r11 + 4 + HEX(C0)]
    push rax                            /* EFlags */
    push HEX(23)                        /* CS */
    mov eax, dword ptr [r11 + 4 + HEX(B8)]
    push rax                            /* Eip */
    mov edi, dword ptr [r11 + 4 + HEX(9C)]
    mov esi, dword ptr [r11 + 4 + HEX(A0)]
    mov ebx, dword ptr [r11 + 4 + HEX(A4)]
    mov edx, dword ptr [r11 + 4 + HEX(A8)]
    mov ecx, dword ptr [r11 + 4 + HEX(AC)]
    mov ebp, dword ptr [r11 + 4 + HEX(B4)]
    mov eax, dword ptr [r11 + 4 + HEX(B0)]
    iretq

END
