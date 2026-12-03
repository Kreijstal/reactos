/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS system libraries
 * FILE:        dll/win32/kernel32/client/amd64/fiber.S
 * PURPOSE:     Fiber context switch code for the amd64 architecture
 * PROGRAMMER:
 */

#include <asm.inc>
#include <ksamd64.inc>

EXTERN BaseThreadStartup:PROC

#define FbCx(Field) (FbFiberContext + Field)

.code64

/*
 * The first switch to a new fiber enters here, on the fiber's own stack,
 * with a zero return address that ends stack walks. The start address and
 * the parameter are in the Rcx and Rdx fields of the fiber context.
 */
PUBLIC BaseFiberStartup
FUNC BaseFiberStartup
    sub rsp, 40
    .ALLOCSTACK 40
    .ENDPROLOG

    mov rax, gs:[TeSelf]
    mov rax, [rax + TeFiberData]
    mov rcx, [rax + FbCx(CxRcx)]
    mov rdx, [rax + FbCx(CxRdx)]
    call BaseThreadStartup

    /* BaseThreadStartup does not return */
    int 3
ENDFUNC


/*
 * VOID WINAPI SwitchToFiber(LPVOID lpFiber)
 *
 * Saves the non-volatile state of the current fiber, makes lpFiber the
 * current fiber of the thread and resumes it where it last called
 * SwitchToFiber, or at BaseFiberStartup for a new fiber.
 */
PUBLIC SwitchToFiber
FUNC SwitchToFiber
    .ENDPROLOG

    mov rdx, gs:[TeSelf]
    mov rax, [rdx + TeFiberData]

    /* Save the non-volatile registers of the current fiber */
    mov [rax + FbCx(CxRbx)], rbx
    mov [rax + FbCx(CxRbp)], rbp
    mov [rax + FbCx(CxRsi)], rsi
    mov [rax + FbCx(CxRdi)], rdi
    mov [rax + FbCx(CxR12)], r12
    mov [rax + FbCx(CxR13)], r13
    mov [rax + FbCx(CxR14)], r14
    mov [rax + FbCx(CxR15)], r15
    movdqu [rax + FbCx(CxXmm6)], xmm6
    movdqu [rax + FbCx(CxXmm7)], xmm7
    movdqu [rax + FbCx(CxXmm8)], xmm8
    movdqu [rax + FbCx(CxXmm9)], xmm9
    movdqu [rax + FbCx(CxXmm10)], xmm10
    movdqu [rax + FbCx(CxXmm11)], xmm11
    movdqu [rax + FbCx(CxXmm12)], xmm12
    movdqu [rax + FbCx(CxXmm13)], xmm13
    movdqu [rax + FbCx(CxXmm14)], xmm14
    movdqu [rax + FbCx(CxXmm15)], xmm15
    stmxcsr [rax + FbCx(CxMxCsr)]
    fnstcw [rax + FbCx(CxFltSave)]

    /* Resume it after this call */
    mov r8, [rsp]
    mov [rax + FbCx(CxRip)], r8
    lea r8, [rsp + 8]
    mov [rax + FbCx(CxRsp)], r8

    /* Save the per-fiber data of the TEB */
    mov r8, [rdx + TeStackLimit]
    mov [rax + FbStackLimit], r8
    mov r8d, [rdx + TeGuaranteedStackBytes]
    mov [rax + FbGuaranteedStackBytes], r8d
    mov r8, [rdx + TeFlsData]
    mov [rax + FbFlsData], r8
    mov r8, [rdx + TeActivationContextStackPointer]
    mov [rax + FbActivationContextStackPointer], r8

    /* Make the new fiber the current one */
    mov [rdx + TeFiberData], rcx
    mov r8, [rcx + FbStackBase]
    mov [rdx + TeStackBase], r8
    mov r8, [rcx + FbStackLimit]
    mov [rdx + TeStackLimit], r8
    mov r8, [rcx + FbDeallocationStack]
    mov [rdx + TeDeallocationStack], r8
    mov r8d, [rcx + FbGuaranteedStackBytes]
    mov [rdx + TeGuaranteedStackBytes], r8d
    mov r8, [rcx + FbFlsData]
    mov [rdx + TeFlsData], r8
    mov r8, [rcx + FbActivationContextStackPointer]
    mov [rdx + TeActivationContextStackPointer], r8

    /* Restore its non-volatile registers */
    ldmxcsr [rcx + FbCx(CxMxCsr)]
    fldcw [rcx + FbCx(CxFltSave)]
    movdqu xmm6, [rcx + FbCx(CxXmm6)]
    movdqu xmm7, [rcx + FbCx(CxXmm7)]
    movdqu xmm8, [rcx + FbCx(CxXmm8)]
    movdqu xmm9, [rcx + FbCx(CxXmm9)]
    movdqu xmm10, [rcx + FbCx(CxXmm10)]
    movdqu xmm11, [rcx + FbCx(CxXmm11)]
    movdqu xmm12, [rcx + FbCx(CxXmm12)]
    movdqu xmm13, [rcx + FbCx(CxXmm13)]
    movdqu xmm14, [rcx + FbCx(CxXmm14)]
    movdqu xmm15, [rcx + FbCx(CxXmm15)]
    mov rbx, [rcx + FbCx(CxRbx)]
    mov rbp, [rcx + FbCx(CxRbp)]
    mov rsi, [rcx + FbCx(CxRsi)]
    mov rdi, [rcx + FbCx(CxRdi)]
    mov r12, [rcx + FbCx(CxR12)]
    mov r13, [rcx + FbCx(CxR13)]
    mov r14, [rcx + FbCx(CxR14)]
    mov r15, [rcx + FbCx(CxR15)]

    /* Continue on its stack */
    mov rsp, [rcx + FbCx(CxRsp)]
    jmp qword ptr [rcx + FbCx(CxRip)]
ENDFUNC

END
