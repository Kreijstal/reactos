
#pragma once

struct _SEH$$_EXCEPTION_RECORD
{
    unsigned long ExceptionCode;
    unsigned long ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    void* ExceptionAddress;
    unsigned long NumberParameters;
    unsigned long long ExceptionInformation[15];
};

struct _SEH$$_EXCEPTION_POINTERS
{
    struct _SEH$$_EXCEPTION_RECORD *ExceptionRecord;
    struct _CONTEXT *ContextRecord;
};

/* Declare our global trampoline function for filter and unwinder */
__asm__(
    ".p2align 4, 0x90\n"
    ".seh_proc __seh2_global_filter_func\n"
    "__seh2_global_filter_func:\n"
    /* r8 is rbp - frame-offset. Calculate the negative frame-offset */
    "\tsub %rbp, %rax\n"
    /* Save all callee-saved registers that the funclet may clobber */
    "\tpush %rbp\n"
    "\t.seh_pushreg %rbp\n"
    "\tpush %rbx\n"
    "\t.seh_pushreg %rbx\n"
    "\tpush %rdi\n"
    "\t.seh_pushreg %rdi\n"
    "\tpush %rsi\n"
    "\t.seh_pushreg %rsi\n"
    "\tpush %r12\n"
    "\t.seh_pushreg %r12\n"
    "\tpush %r13\n"
    "\t.seh_pushreg %r13\n"
    "\tpush %r14\n"
    "\t.seh_pushreg %r14\n"
    "\tpush %r15\n"
    "\t.seh_pushreg %r15\n"
    /*
     * The funclet is code of the parent function: it stores the outgoing
     * arguments of its calls rsp-relative, at the offsets the parent uses
     * (a call with 7 arguments writes up to [rsp + 0x30]). Reserve room for
     * 33 argument slots below the save area, so they don't overwrite it.
     * The funclet may also use any nonvolatile xmm register the parent
     * saved in its prologue, so save them as well (unaligned, the funclet
     * may be called from a function GCC considers a leaf).
     */
    "\tsub $440, %rsp\n"
    "\t.seh_stackalloc 440\n"
    "\tmovups %xmm6, 272(%rsp)\n"
    "\t.seh_savexmm %xmm6, 272\n"
    "\tmovups %xmm7, 288(%rsp)\n"
    "\t.seh_savexmm %xmm7, 288\n"
    "\tmovups %xmm8, 304(%rsp)\n"
    "\t.seh_savexmm %xmm8, 304\n"
    "\tmovups %xmm9, 320(%rsp)\n"
    "\t.seh_savexmm %xmm9, 320\n"
    "\tmovups %xmm10, 336(%rsp)\n"
    "\t.seh_savexmm %xmm10, 336\n"
    "\tmovups %xmm11, 352(%rsp)\n"
    "\t.seh_savexmm %xmm11, 352\n"
    "\tmovups %xmm12, 368(%rsp)\n"
    "\t.seh_savexmm %xmm12, 368\n"
    "\tmovups %xmm13, 384(%rsp)\n"
    "\t.seh_savexmm %xmm13, 384\n"
    "\tmovups %xmm14, 400(%rsp)\n"
    "\t.seh_savexmm %xmm14, 400\n"
    "\tmovups %xmm15, 416(%rsp)\n"
    "\t.seh_savexmm %xmm15, 416\n"
    "\t.seh_endprologue\n"
    /* rdx is the original stack pointer, fix it up to be the frame pointer */
    "\tsub %rax, %rdx\n"
    /* Restore frame pointer. */
    "\tmov %rdx, %rbp\n"
    /* Actually execute the filter funclet */
    "\tjmp *%r8\n"
    "__seh2_global_filter_func_exit:\n"
    "\t.p2align 4\n"
    "\tmovups 272(%rsp), %xmm6\n"
    "\tmovups 288(%rsp), %xmm7\n"
    "\tmovups 304(%rsp), %xmm8\n"
    "\tmovups 320(%rsp), %xmm9\n"
    "\tmovups 336(%rsp), %xmm10\n"
    "\tmovups 352(%rsp), %xmm11\n"
    "\tmovups 368(%rsp), %xmm12\n"
    "\tmovups 384(%rsp), %xmm13\n"
    "\tmovups 400(%rsp), %xmm14\n"
    "\tmovups 416(%rsp), %xmm15\n"
    "\tadd $440, %rsp\n"
    "\tpop %r15\n"
    "\tpop %r14\n"
    "\tpop %r13\n"
    "\tpop %r12\n"
    "\tpop %rsi\n"
    "\tpop %rdi\n"
    "\tpop %rbx\n"
    "\tpop %rbp\n"
    "\tret\n"
    "\t.seh_endproc");

/*
 * Cleanup of the try body: it runs when control leaves the try body by a jump
 * (return, goto, break or continue, with or without _SEH2_YIELD) and calls
 * the __finally, with _SEH2_AbnormalTermination() true, as MSVC does. Leaving
 * it normally or with _SEH2_LEAVE clears the handler first, and an __except
 * scope has no handler to call. It calls the handler like __C_specific_handler
 * does: rcx is the abnormal termination flag, rdx the establisher frame (rbp).
 * GCC runs it after evaluating a return value, and runs the cleanups of nested
 * try bodies from the innermost one out.
 */
#ifdef __SSE__
#define _SEH2$_XMM_CLOBBERS , "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5"
#else
#define _SEH2$_XMM_CLOBBERS
#endif
static __inline__ __attribute__((__always_inline__))
void
__seh2_leave_try_body(void **__seh2$$handler_slot__)
{
    void *__seh2$$handler__ = *__seh2$$handler_slot__;
    if (__seh2$$handler__)
    {
        __asm__ __volatile__(
            "\tmov %%rbp, %%rdx\n"
            "\tmov $1, %%ecx\n"
            "\tcall *%0\n"
            : "+a" (__seh2$$handler__)
            : /* No input */
            : "rcx", "rdx", "r8", "r9", "r10", "r11", "memory", "cc"
              _SEH2$_XMM_CLOBBERS);
    }
}

/*
 * The filter, the __finally and the __except are entered from the dispatcher:
 * the registers hold its values, or those of the place in the try body that
 * raised the exception. GCC must neither expect a variable in a register there
 * nor save one from a register at the entry. So every jump GCC knows to these
 * places clobbers all registers, and one of them is in front of the try body,
 * as the variables have to be in memory when the body starts. gcc_plugin_seh
 * keeps those in memory that change in the body, the filter or the __finally.
 */
#define _SEH2$_ALL_CLOBBERS                                                             \
    "rax", "rbx", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11", "r12", "r13",   \
    "r14", "r15", "memory", "cc"

#define STRINGIFY(a) #a
#define EMIT_PRAGMA_(params) \
    _Pragma( STRINGIFY(params) )
#define EMIT_PRAGMA(type,line) \
    EMIT_PRAGMA_(REACTOS seh(type,line))

#define _SEH3$_EMIT_DEFS_AND_PRAGMA__(Line, Type)                                   \
    /* Emit assembler constants with line number to be individual */                \
    __asm__ __volatile__ goto ("\n"                                                 \
        "\t__seh2$$begin_try__" #Line "=%l0\n" /* Begin of tried code */            \
        "\t__seh2$$end_try__" #Line "=%l1 + 1\n" /* End of tried code */            \
        "\t__seh2$$filter__" #Line "=%l2\n" /* Filter function */                   \
        "\t__seh2$$begin_except__" #Line "=%l3\n" /* Called on except */            \
            : /* No output */                                                       \
            : /* No input */                                                        \
            : _SEH2$_ALL_CLOBBERS                                                   \
            : __seh2$$begin_try__,                                                  \
              __seh2$$end_try__,                                                    \
              __seh2$$filter__,                                                     \
              __seh2$$begin_except__);                                              \
    /* Call our home-made pragma */                                                 \
    EMIT_PRAGMA(Type,Line)

#define _SEH3$_EMIT_DEFS_AND_PRAGMA_(Line, Type) _SEH3$_EMIT_DEFS_AND_PRAGMA__(Line, Type)
#define _SEH3$_EMIT_DEFS_AND_PRAGMA(Type) _SEH3$_EMIT_DEFS_AND_PRAGMA_(__LINE__, Type)

#define _SEH2_TRY                                                                   \
{                                                                                   \
    __label__ __seh2$$filter__;                                                     \
    __label__ __seh2$$begin_except__;                                               \
    __label__ __seh2$$begin_try__;                                                  \
    __label__ __seh2$$end_try__;                                                    \
    __label__ __seh2$$set_handler__;                                                \
    /*                                                                              \
     * rsp of the function body. Filters and __finally blocks run on the stack     \
     * of the dispatcher, so an exception they raise that an __except of this      \
     * function handles lands there with their rsp: the __except restores it.      \
     */                                                                             \
    void * volatile __seh2$$frame_rsp__;                                            \
    /* The __finally to call when the try body is left by a jump (or NULL) */      \
    void *__seh2$$handler__;                                                        \
    __asm__ __volatile__ ("mov %%rsp, %0" : "=m" (__seh2$$frame_rsp__));            \
    /* An exception may come at any time from here on */                            \
    __asm__ __volatile__ goto ("" : : : _SEH2$_ALL_CLOBBERS                         \
                                  : __seh2$$filter__, __seh2$$begin_except__);      \
    /* Whether this is an __except or a __finally is only known after the body */  \
    goto __seh2$$set_handler__;                                                     \
    /*                                                                              \
     * We close the current SEH block for this function and install our own.        \
     * At this point GCC emitted its prologue, and if it saves more                 \
     * registers, the relevant instruction will be valid for our scope as well.     \
     * We also count the number of try blocks at assembly level                     \
     * to properly set the handler data when we're done.                            \
     */                                                                             \
__seh2$$begin_try__:                                                                \
    {                                                                               \
        __label__ __seh2$$leave_scope__;                                            \
        void *__seh2$$leave_handler__                                               \
            __attribute__((__cleanup__(__seh2_leave_try_body))) = __seh2$$handler__; \
        __asm__ __volatile__ goto ("" : : : : __seh2$$leave_scope__);

#define _SEH2_EXCEPT(...)                                                                       \
__seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                                                   \
        __seh2$$leave_handler__ = (void*)0;                                                     \
    }                                                                                           \
__seh2$$end_try__:(void)0;                                                                      \
    if (0)                                                                                      \
    {                                                                                           \
        /* Leaving the try body of an __except by a jump has nothing to run */                  \
        __seh2$$set_handler__:                                                                  \
        __seh2$$handler__ = (void*)0;                                                           \
        goto __seh2$$begin_try__;                                                               \
    }                                                                                           \
    /* Call our home-made pragma */                                                             \
    _SEH3$_EMIT_DEFS_AND_PRAGMA(__seh$$except);                                                 \
    if (0)                                                                                      \
    {                                                                                           \
        __label__ __seh2$$leave_scope__;                                                        \
        volatile long __MINGW_ATTRIB_UNUSED __seh2$$exception_code__;                                    \
        /* Add our handlers to the list */                                                      \
        if (0)                                                                                  \
        {                                                                                       \
            /* Jump to the global filter. Tell it where the filter funclet lies */              \
            __label__ __seh2$$filter_funclet__;                                                 \
            __seh2$$filter__:                                                                   \
            __asm__ __volatile__ goto(                                                          \
                "\tleaq %l1(%%rip), %%r8\n"                                                     \
                "\tjmp __seh2_global_filter_func\n"                                             \
                : /* No output */                                                               \
                : "a"(__builtin_frame_address(0))                                               \
                : "%r8"                                                                         \
                : __seh2$$filter_funclet__);                                                    \
            /* Actually declare our filter funclet */                                           \
            struct _SEH$$_EXCEPTION_POINTERS* __seh2$$exception_ptr__;                                \
            __seh2$$filter_funclet__:                                                           \
            /* At this point, the compiler can't count on any register being valid */           \
            __asm__ __volatile__(""                                                             \
                : "=c"(__seh2$$exception_ptr__) /* First argument of the filter function */     \
                : /* No input */                                                                \
                : /* Everything */                                                              \
                "%rax", "%rbx","%rdx", "%rdi", "%rsi",                                          \
                "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15");                  \
            /* Save exception code */                                                           \
            __seh2$$exception_code__ = __seh2$$exception_ptr__->ExceptionRecord->ExceptionCode; \
            /* Actually evaluate our filter and return via eax */                               \
            long __seh2$$filter_funclet_ret = ((__VA_ARGS__));                                  \
            /* Go back to the global filter function with result in eax */                      \
            __asm__ __volatile__("jmp __seh2_global_filter_func_exit"                           \
                : /* No output */                                                               \
                : "a"(__seh2$$filter_funclet_ret));                                             \
        }                                                                                       \
        /* Protect us from emitting instructions to jump back to the filter function */         \
        enum                                                                                    \
        {                                                                                       \
            __seh2$$abnormal_termination__ = 0                                                  \
        };                                                                                      \
        __seh2$$begin_except__:                                                                 \
        __asm__ __volatile__ ("mov %0, %%rsp" : : "m" (__seh2$$frame_rsp__) : "memory");

#define _SEH2_FINALLY                                                                       \
__seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                                               \
        __seh2$$leave_handler__ = (void*)0;                                                 \
    }                                                                                       \
__seh2$$end_try__:                                                                          \
__seh2$$begin_except__: __MINGW_ATTRIB_UNUSED;                                              \
    if (0)                                                                                  \
    {                                                                                       \
        /* Leaving the try body by a jump calls the __finally through its entry point */   \
        __seh2$$set_handler__:                                                              \
        __seh2$$handler__ = &&__seh2$$filter__;                                             \
        goto __seh2$$begin_try__;                                                           \
    }                                                                                       \
    /* Call our home-made pragma */                                                         \
    _SEH3$_EMIT_DEFS_AND_PRAGMA(__seh$$finally);                                            \
    if (1)                                                                                  \
    {                                                                                       \
        __label__ __seh2$$finally__;                                                        \
        __label__ __seh2$$begin_finally__;                                                  \
        __label__ __seh2$$leave_scope__;                                                    \
        __asm__ __volatile__ goto("" : : : _SEH2$_ALL_CLOBBERS : __seh2$$finally__);        \
        int __seh2$$abnormal_termination__;                                                 \
        if (0)                                                                              \
        {                                                                                   \
            /* Jump to the global trampoline. Tell it where the unwind code really lies */  \
            __seh2$$filter__: __MINGW_ATTRIB_UNUSED;                                        \
            __seh2$$finally__: __MINGW_ATTRIB_UNUSED;                                       \
            __asm__ __volatile__ goto(                                                      \
                "\t\n"                                                                      \
                "\tleaq %l1(%%rip), %%r8\n"                                                 \
                "\tjmp __seh2_global_filter_func\n"                                         \
                : /* No output */                                                           \
                : "a"(__builtin_frame_address(0))                                           \
                : "%r8"                                                                     \
                : __seh2$$begin_finally__);                                                 \
        }                                                                                   \
                                                                                            \
        /* Zero-out rcx to indicate normal termination */                                   \
        __asm__ __volatile__("xor %%rcx, %%rcx"                                             \
            : /* No output */                                                               \
            : /* No input */                                                                \
            : /* Everything - We might come from __C_specific_handler here */               \
            "%rax", "%rbx", "%rcx", "%rdx", "%rdi", "%rsi",                                 \
            "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15");                  \
        /* Actually declare our finally funclet */                                          \
        __seh2$$begin_finally__:                                                            \
        __asm__ __volatile__(""                                                             \
            : "=c" (__seh2$$abnormal_termination__));

#define _SEH2_END                                                                   \
        __seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                               \
        if (__seh2$$abnormal_termination__)                                         \
        {                                                                           \
            __asm__("jmp __seh2_global_filter_func_exit");                          \
        }                                                                           \
    }                                                                               \
}

#define _SEH2_GetExceptionInformation() ((struct _EXCEPTION_POINTERS*)__seh2$$exception_ptr__)
#define _SEH2_GetExceptionCode() __seh2$$exception_code__
#define _SEH2_AbnormalTermination() __seh2$$abnormal_termination__
#define _SEH2_LEAVE goto __seh2$$leave_scope__
#define _SEH2_YIELD(__stmt) __stmt
#define _SEH2_VOLATILE volatile

#undef __try // undef from GCC's stl
#define __try _SEH2_TRY
#define __except _SEH2_EXCEPT
#define __finally _SEH2_FINALLY
#define __endtry _SEH2_END
#define __leave goto __seh2$$leave_scope__
#define _exception_info() ((struct _EXCEPTION_POINTERS*)__seh2$$exception_ptr__)
#define _exception_code() __seh2$$exception_code__
#define _abnormal_termination() __seh2$$abnormal_termination__
