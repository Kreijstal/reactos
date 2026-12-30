#include <asm.inc>

.code64

PUBLIC __readfsdword
__readfsdword:
    mov eax, fs:[rcx]
    ret

/*
 * Both ways into 32-bit code keep the stack pointer of their 64-bit frame in
 * the CPU area of the thread (WOW64_CPU_AREA.ReturnFrame) and the one of the
 * frame before on the stack. No register does for this: an exception which the
 * 32-bit code handles goes through 64-bit code, and the context it goes on with
 * has no r8-r15.
 */
#define CPU_AREA_RETURN_FRAME HEX(2D0)

PUBLIC EnterApc32
EnterApc32:
    push r12
    push r13
    push r14
    push r15
    mov rax, qword ptr gs:[HEX(30)]             /* native TEB */
    mov rax, qword ptr [rax + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
    push qword ptr [rax + CPU_AREA_RETURN_FRAME]
    push rax
    mov qword ptr [rax + CPU_AREA_RETURN_FRAME], rsp

    /* Match the Windows WoW64 transition register contract. */
    mov r15, rsp
    mov r12, r8
    mov r13, r9
    mov r14, rsp

    sub rsp, rdx

    push rdi
    push rsi

    mov rsi, rcx
    mov rcx, rdx
    lea rdi, [rsp + 16]
    cld
    rep movsb

    pop rsi
    pop rdi

    lea ecx, [return32]
    mov [rsp + 16], ecx

    .byte HEX(48)
    retf
return32:
    call l
l:
    pop rax
    add eax, return64 - l
    push HEX(33)
    push rax
    retf
return64:
    mov rax, qword ptr gs:[HEX(30)]             /* native TEB */
    mov rax, qword ptr [rax + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
    mov rsp, qword ptr [rax + CPU_AREA_RETURN_FRAME]
    pop rax
    pop qword ptr [rax + CPU_AREA_RETURN_FRAME]
    pop r15
    pop r14
    pop r13
    pop r12
    ret

PUBLIC SetupFs
SetupFs:
    mov fs, rcx
    ret

/*
 * ULONG Wow64CallFunction32(ULONG Function, PULONG Arguments, ULONG Count)
 *
 * Calls 32-bit code that returns normally (an APC routine), on the current
 * stack, which is below 4 GB like every WoW64 thread stack. The 32-bit code
 * clobbers rbx/rbp/rsi/rdi (their upper halves too) and xmm6/xmm7, and
 * r12-r15 when it handles an exception.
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
    mov rax, qword ptr gs:[HEX(30)]             /* native TEB */
    mov rax, qword ptr [rax + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
    mov r10, qword ptr [rax + CPU_AREA_RETURN_FRAME]
    mov qword ptr [rsp + 32], r10
    mov qword ptr [rax + CPU_AREA_RETURN_FRAME], rsp

    /* Copy the arguments to a 16-byte aligned 32-bit frame */
    mov r12d, ecx
    mov ecx, r8d
    shl rcx, 2
    sub rsp, rcx
    and rsp, -16
    mov rsi, rdx
    mov rdi, rsp
    cld
    rep movsb

    /* 32-bit return address, then the far return frame into the function */
    lea rax, [rip + Wow64CallFunction32Return32]
    sub rsp, 4
    mov dword ptr [rsp], eax
    sub rsp, 8
    mov dword ptr [rsp], r12d
    mov dword ptr [rsp + 4], HEX(23)
    .byte HEX(0CB)                      /* retf -> CS=0x23, EIP=Function */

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
    mov r11, qword ptr gs:[HEX(30)]             /* native TEB */
    mov r11, qword ptr [r11 + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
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
 * then far-return back to compat mode and near-ret to the guest with the NTSTATUS
 * still in eax.  wow64.dll is mapped below 4 GB, so the 64-bit landing pad and the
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
    mov r11, qword ptr gs:[HEX(30)]     /* native TEB */
    mov r11, qword ptr [r11 + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
    test r11, r11
    jz KiWow64ScSaved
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
KiWow64ScSaved:
    mov ecx, eax                        /* rcx = ServiceNumber (zero-extended) */
    and rsp, -16                        /* 16-byte align for the x64 ABI */
    sub rsp, 48                         /* 32 home/shadow + 16 for our own save slot */
    mov [rsp + 40], r10                 /* spill the 32-bit rsp ABOVE the shadow area;
                                           a volatile reg would be clobbered by the call
                                           (and by the syscall inside it, which uses r10) */
    call Wow64SystemServiceEx           /* eax = NTSTATUS */
    mov rsp, [rsp + 40]                 /* restore the 32-bit stack pointer */

    /*
     * A context set for this thread while it was in the call (SetThreadContext,
     * the kernel's ThreadWow64Context) is in the CPU area with
     * WOW64_CPURESERVED_FLAG_RESET_STATE: go on with that instead, as on
     * Windows.
     */
    mov r11, qword ptr gs:[HEX(30)]     /* native TEB */
    mov r11, qword ptr [r11 + HEX(1480) + 8]    /* TlsSlots[WOW64_TLS_CPURESERVED] */
    test r11, r11
    jz KiWow64ScReturn
    test word ptr [r11], 1              /* Flags & RESET_STATE */
    jnz KiWow64ScReset
KiWow64ScReturn:
    lea r11, [rip + KiWow64ScBack32]
    sub rsp, 8                          /* scratch far-return frame below guest ret */
    mov dword ptr [rsp], r11d           /* offset: KiWow64ScBack32 (below 4 GB) */
    mov dword ptr [rsp + 4], HEX(23)    /* selector: compat-mode code (CS=0x23) */
    .byte HEX(0CB)                      /* retf -> CS=0x23, EIP=KiWow64ScBack32 */
KiWow64ScBack32:
    /* 32-bit (CS=0x23): eax=NTSTATUS, [esp]=guest return addr */
    .byte HEX(0C3)                      /* ret -> back to the 32-bit caller */

KiWow64ScReset:
    /* 64-bit, rsp = the 32-bit stack pointer, r11 = the CPU area */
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
