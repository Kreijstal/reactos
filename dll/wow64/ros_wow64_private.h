/*
 * WoW64 private definitions
 *
 * Copyright 2021 Alexandre Julliard
 * Copyright 2025 Marcin Jabłoński
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#pragma once

/* WOW64 directory: resolved dynamically via %SystemRoot%\SysWOW64 */

#define WIN32_NO_STATUS
#include <windows.h>
#include <stdio.h>
#include <assert.h>
#include <ntndk.h>
#include "wine/struct32.h"

#include <debug.h>

/*
 * Wine's sync.c refers to the legacy LPC type names.  ReactOS's NDK exposes the
 * modern PORT_MESSAGE name instead and has no PORT_SECTION_READ/WRITE at all,
 * and <wine/winternl.h> (which does declare them) is not part of this module's
 * include set.  Provide the legacy aliases here rather than diverging the Wine
 * source.  They appear only in wow64_NtAcceptConnectPort, which is an
 * unimplemented stub that merely prints the pointers, so these names exist to
 * satisfy the declarations.  Layouts match <wine/winternl.h>.
 */
typedef PORT_MESSAGE LPC_MESSAGE, *PLPC_MESSAGE;

typedef struct _LPC_SECTION_WRITE
{
    ULONG Length;
    HANDLE SectionHandle;
    ULONG SectionOffset;
    ULONG ViewSize;
    PVOID ViewBase;
    PVOID TargetViewBase;
} LPC_SECTION_WRITE, *PLPC_SECTION_WRITE;

typedef struct _LPC_SECTION_READ
{
    ULONG Length;
    ULONG ViewSize;
    PVOID ViewBase;
} LPC_SECTION_READ, *PLPC_SECTION_READ;

#define WOW64_TLS_CPURESERVED      1
#define WOW64_TLS_TEMPLIST         3
#define WOW64_TLS_USERCALLBACKDATA 5
#define WOW64_TLS_APCLIST          7
#define WOW64_TLS_FILESYSREDIR     8
#define WOW64_TLS_WOW64INFO        10
#define WOW64_TLS_MAX_NUMBER       19

/* FIXME: Whatever Wine uses treats %u as something else than DPRINT1. 
 * Don't print, so this doesn't crash (this shouldn't crash either way, but for
 * some reason, SEH fails to RtlUnwindEx: investigate) */
#define FIXME(...) do { DPRINT1("WOW64 FIXME: "); DPRINT1(__VA_ARGS__); } while(0);

static inline ULONG get_ulong( UINT **args ) { return *(*args)++; }
static inline HANDLE get_handle( UINT **args ) { return UlongToHandle( *(*args)++ ); }
static inline void *get_ptr( UINT **args ) { return ULongToPtr( *(*args)++ ); }

extern ULONG_PTR highest_user_address;
extern ULONG_PTR default_zero_bits;

extern PVOID NtDll32LdrpRoutine;
extern PVOID NtDll32KiUserExceptionDispatcher;

static ULONG_PTR args_alignment = 4;
static USHORT current_machine = IMAGE_FILE_MACHINE_I386;
#ifdef _M_ARM64
static USHORT native_machine = IMAGE_FILE_MACHINE_ARM64;
#else
static USHORT native_machine = IMAGE_FILE_MACHINE_AMD64;
#endif

#define WINE_WOW_IMPL_CASE(name) case Num ## name: {\
    NTSTATUS WINAPI wow64_Nt ## name (UINT* pArgs); \
    status = wow64_Nt ## name (pArgs); \
    break; }

#ifndef _M_ARM64
unsigned long __readfsdword(unsigned long);

/* These are raw machine-code thunks that get called as functions, so they must
 * live in an executable section.  MSVC honours __declspec(allocate(".text")),
 * but under GCC/Clang ReactOS expands __declspec(x) to __attribute__((x)) and
 * there is no "allocate" attribute, so the blobs silently fall back into the
 * non-executable .data section and faulting on instruction fetch when invoked.
 * Use the real section attribute on those toolchains. */
#if defined(__GNUC__) || defined(__clang__)
#define WOW64_EXEC_SECTION __attribute__((section(".text")))
#else
#pragma section(".text")
#define WOW64_EXEC_SECTION __declspec(allocate(".text"))
#endif

WOW64_EXEC_SECTION
static unsigned char FarReturn64Impl[] =
{
    0x48, /* REX.W */
    0xCB  /* retf*/
};

WOW64_EXEC_SECTION
static unsigned char FarReturn32Impl[] =
{
    0xCB  /* retf */
};

WOW64_EXEC_SECTION
static unsigned char Enter32Impl[] =
{
    0x48, 0x89, 0xCC, /* mov rsp, rcx */
    0x48,             /* REX.W */
    0xCB              /* retf*/
};

#endif

NTSTATUS 
WINAPI 
Wow64KiUserCallbackDispatcher(ULONG nCallback, 
                              PVOID IN pArgs, 
                              ULONG nArgLen, 
                              PVOID* OUT ppReturn, 
                              PULONG OUT pnRetLen);

/* header for Wow64AllocTemp blocks; probably not the right layout */
struct mem_header
{
    struct mem_header *next;
    void *__pad;
    BYTE data[1];
};

PVOID
WINAPI
Wow64AllocateTemp(SIZE_T size);

VOID
Wow64FreeTempData(VOID);

#ifndef _M_ARM64
/* TODO: Refactor, all of this could be done in a cleaner way */
static
ULONG_PTR
CallOrJump32(ULONG Address, ULONG nArgc, PULONG Args, BOOL bJump)
{    
#define MAX_ARGS 32
#pragma pack(push, 1)
    struct Enter32
    {
        ULONG_PTR Rip32;
        ULONG_PTR SegCs32;
        ULONG     FarReturn32;
        ULONG     Arguments[0];
    };
    
    struct Leave32
    {
        ULONG Rip64;
        ULONG SegCs64;
    };        
    
    typedef ULONG_PTR(*Enter32ImplType)(struct Enter32* enter);
    
    Enter32ImplType pfnEnter32 = (Enter32ImplType)Enter32Impl;
    struct Leave32* leave;
    struct Enter32* enter;
    
    /* Skip the return address for jumps */
    nArgc -= bJump;
    
    BYTE StackBuffer[sizeof(struct Enter32) + sizeof(struct Leave32) + MAX_ARGS * sizeof(ULONG)];
    
    leave = (struct Leave32*)(StackBuffer + sizeof(StackBuffer) - sizeof(*leave));
    enter = (struct Enter32*)(StackBuffer + sizeof(StackBuffer) - sizeof(*leave) 
                              - sizeof(*enter) - sizeof(ULONG) * nArgc);
#pragma pack(pop)
    
    ASSERT(nArgc <= MAX_ARGS);
    
    if (!bJump)
    {
        enter->FarReturn32 = PtrToUlong(FarReturn32Impl);
    }
    
    for (int i = 0; i < nArgc + bJump; i++)
    {
        (enter->Arguments - bJump)[i] = Args[i];
    }
    
    enter->Rip32 = (ULONG_PTR) Address;
    enter->SegCs32 = 0x23;
    
    leave->Rip64 = PtrToUlong(_ReturnAddress());
    leave->SegCs64 = 0x33;
    
    pfnEnter32(enter);
    
    /* We should never get here. */
    ASSERT(FALSE);
    return 0;
#undef MAX_ARGS
}

static inline int Call32(ULONG Addr, ULONG nArgc, PULONG Args)
{
    return CallOrJump32(Addr, nArgc, Args, FALSE);
}

static inline int Jump32(ULONG Addr, ULONG nArgc, PULONG Args)
{
    return CallOrJump32(Addr, nArgc, Args, TRUE);
}

static inline PTEB32 NtCurrentTeb32()
{
    return (PTEB32)(ULONG_PTR)__readfsdword(0x18);
}

#else
static inline PTEB32 NtCurrentTeb32(VOID)
{
    return PS_GET_TEB32_FROM_TEB(NtCurrentTeb());
}
#endif

static inline PPEB32 NtCurrentPeb32()
{
    return (PPEB32)UlongToPtr(NtCurrentTeb32()->ProcessEnvironmentBlock);
}

struct object_attr64
{
    OBJECT_ATTRIBUTES   attr;
    UNICODE_STRING      str;
    SECURITY_DESCRIPTOR sd;
};

struct user_callback_frame
{
    struct user_callback_frame *prev_frame;
    struct mem_header          *temp_list;
    void                      **ret_ptr;
    ULONG                      *ret_len;
    NTSTATUS                    status;
    jmp_buf                     jmpbuf;
};

typedef struct user_callback_frame USER_CALLBACK_FRAME, *PUSER_CALLBACK_FRAME;
typedef OBJECT_ATTRIBUTES32 *POBJECT_ATTRIBUTES32;

typedef struct tagSYSTEM_SERVICE_TABLE
{
    ULONG_PTR *ServiceTable;
    ULONG_PTR *CounterTable;
    ULONG_PTR ServiceLimit;
    BYTE *ArgumentTable;
} SYSTEM_SERVICE_TABLE, *PSYSTEM_SERVICE_TABLE;

typedef struct _I386_FLOATING_SAVE_AREA
{
    DWORD ControlWord;
    DWORD StatusWord;
    DWORD TagWord;
    DWORD ErrorOffset;
    DWORD ErrorSelector;
    DWORD DataOffset;
    DWORD DataSelector;
    BYTE  RegisterArea[80];
    DWORD Cr0NpxState;
} I386_FLOATING_SAVE_AREA, *PI386_FLOATING_SAVE_AREA;

#include "pshpack4.h"
typedef struct _I386_CONTEXT 
{
    ULONG ContextFlags;
    ULONG Dr0;
    ULONG Dr1;
    ULONG Dr2;
    ULONG Dr3;
    ULONG Dr6;
    ULONG Dr7;
    I386_FLOATING_SAVE_AREA FloatSave;
    ULONG SegGs;
    ULONG SegFs;
    ULONG SegEs;
    ULONG SegDs;
    ULONG Edi;
    ULONG Esi;
    ULONG Ebx;
    ULONG Edx;
    ULONG Ecx;
    ULONG Eax;
    ULONG Ebp;
    ULONG Eip;
    ULONG SegCs;
    ULONG EFlags;
    ULONG Esp;
    ULONG SegSs;
    UCHAR ExtendedRegisters[512];
} I386_CONTEXT, *PI386_CONTEXT;
C_ASSERT(sizeof(I386_CONTEXT) == 716);

/*
 * The thread's CPU area, TEB TlsSlots[WOW64_TLS_CPURESERVED]: Windows'
 * WOW64_CPURESERVED followed by the 32-bit context. While the thread runs
 * 64-bit code (a system call), Context holds the 32-bit state it left, which
 * the kernel reports for ThreadWow64Context (GetThreadContext).
 * KiWow64SystemCall32 (srasm.S) fills it at the offsets asserted here.
 */
typedef struct _WOW64_CPU_AREA
{
    USHORT Flags;
    USHORT Machine;
    I386_CONTEXT Context;
} WOW64_CPU_AREA, *PWOW64_CPU_AREA;
C_ASSERT(FIELD_OFFSET(WOW64_CPU_AREA, Context) == 4);
C_ASSERT(FIELD_OFFSET(WOW64_CPU_AREA, Context.Edi) == 4 + 0x9C);
C_ASSERT(FIELD_OFFSET(WOW64_CPU_AREA, Context.Esp) == 4 + 0xC4);
#include "poppack.h"

typedef struct _WOW64_PATH_REDIRECTION
{
    UNICODE_STRING From;
    UNICODE_STRING To;
} WOW64_PATH_REDIRECTION, *PWOW64_PATH_REDIRECTION;

static
BOOLEAN
RedirectPath(const WOW64_PATH_REDIRECTION* Redirection,
             POBJECT_ATTRIBUTES ObjectAttributes)
{
    PUNICODE_STRING ObjectName = ObjectAttributes->ObjectName;
    const UNICODE_STRING* FromUnexpanded = &Redirection->From;
    const UNICODE_STRING* ToUnexpanded = &Redirection->To;

    NTSTATUS Status;

    UNICODE_STRING From, To;
    WCHAR FromBuffer[MAX_PATH] = { 0 };
    WCHAR ToBuffer[MAX_PATH] = { 0 };

    PUNICODE_STRING Buffer;
    USHORT NewLength;

    /* Expand environment variables in the redirection patterns */
    RtlInitEmptyUnicodeString(&From, FromBuffer, sizeof(FromBuffer));
    Status = RtlExpandEnvironmentStrings_U(NULL,
                                           (PUNICODE_STRING)FromUnexpanded,
                                           &From,
                                           NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WOW64: RedirectPath: From expansion failed: 0x%lx\n", Status);
        return FALSE;
    }

    /* Path must be at least as long as the prefix to match */
    if (ObjectName->Length < From.Length)
        return FALSE;

    /* Check for case-insensitive prefix match of whole path components */
    if (_wcsnicmp(ObjectName->Buffer, From.Buffer, From.Length / sizeof(WCHAR)) != 0)
        return FALSE;
    if (ObjectName->Length > From.Length &&
        ObjectName->Buffer[From.Length / sizeof(WCHAR)] != L'\\')
        return FALSE;

    /* Match found - expand the To pattern */
    RtlInitEmptyUnicodeString(&To, ToBuffer, sizeof(ToBuffer));
    Status = RtlExpandEnvironmentStrings_U(NULL,
                                           (PUNICODE_STRING)ToUnexpanded,
                                           &To,
                                           NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WOW64: RedirectPath: To expansion failed: 0x%lx\n", Status);
        return FALSE;
    }

    /* Build the redirected path */
    NewLength = ObjectName->Length - From.Length + To.Length;
    Buffer = Wow64AllocateTemp(sizeof(*Buffer) + NewLength);
    if (!Buffer)
        return FALSE;

    Buffer->Buffer = (PWCHAR)(((ULONG_PTR)Buffer) + sizeof(*Buffer));
    Buffer->Length = NewLength;
    Buffer->MaximumLength = NewLength;

    RtlCopyMemory(Buffer->Buffer, To.Buffer, To.Length);
    RtlCopyMemory(Buffer->Buffer + To.Length / sizeof(WCHAR),
                  ObjectName->Buffer + From.Length / sizeof(WCHAR),
                  ObjectName->Length - From.Length);

    ObjectAttributes->ObjectName = Buffer;
    return TRUE;
}

/* Does the path start with the given path, as whole components? */
static BOOLEAN PathHasPrefix(PCUNICODE_STRING Path, PCUNICODE_STRING Prefix)
{
    if (Path->Length < Prefix->Length ||
        _wcsnicmp(Path->Buffer, Prefix->Buffer, Prefix->Length / sizeof(WCHAR)) != 0)
        return FALSE;
    return Path->Length == Prefix->Length ||
           Path->Buffer[Prefix->Length / sizeof(WCHAR)] == L'\\';
}

static BOOLEAN GetFileRedirect(OBJECT_ATTRIBUTES* attr)
{
    /* What stays in System32 for 32-bit processes too, as on Windows */
    static const PCWSTR NoRedirect[] =
    {
        L"\\catroot", L"\\catroot2", L"\\driverstore",
        L"\\drivers\\etc", L"\\logfiles", L"\\spool"
    };
    static const WOW64_PATH_REDIRECTION Sysnative =
    {
        RTL_CONSTANT_STRING(L"\\??\\%SystemRoot%\\Sysnative"),
        RTL_CONSTANT_STRING(L"\\??\\%SystemRoot%\\System32")
    };
    static const UNICODE_STRING System32 = RTL_CONSTANT_STRING(L"\\??\\%SystemRoot%\\system32");

    if (!attr || !attr->ObjectName || !attr->ObjectName->Buffer)
    {
        return FALSE;
    }

    /* Sysnative names the real System32 to a 32-bit process */
    if (RedirectPath(&Sysnative, attr))
    {
        return TRUE;
    }

    /* The guest's Wow64DisableWow64FsRedirection stores non-zero here */
    if (PtrToUlong(NtCurrentTeb()->TlsSlots[WOW64_TLS_FILESYSREDIR]) != 0)
    {
        return FALSE;
    }

    {
        WCHAR Buffer[MAX_PATH];
        UNICODE_STRING Expanded, Rest;
        size_t i;

        RtlInitEmptyUnicodeString(&Expanded, Buffer, sizeof(Buffer));
        if (NT_SUCCESS(RtlExpandEnvironmentStrings_U(NULL, (PUNICODE_STRING)&System32, &Expanded, NULL)) &&
            PathHasPrefix(attr->ObjectName, &Expanded))
        {
            Rest.Buffer = attr->ObjectName->Buffer + Expanded.Length / sizeof(WCHAR);
            Rest.Length = Rest.MaximumLength = attr->ObjectName->Length - Expanded.Length;
            for (i = 0; i < sizeof(NoRedirect) / sizeof(*NoRedirect); i++)
            {
                UNICODE_STRING Exempt;

                RtlInitUnicodeString(&Exempt, NoRedirect[i]);
                if (PathHasPrefix(&Rest, &Exempt))
                    return FALSE;
            }
        }
    }

    static const WOW64_PATH_REDIRECTION Redirections[] = 
    {
    /* TODO: system directory shouldn't be hardcoded here */
#define REDIRECTION(From, To) { RTL_CONSTANT_STRING(From), RTL_CONSTANT_STRING(To) }
#ifdef TMP_WOW_DIR
        REDIRECTION(L"\\??\\%SystemRoot%\\system32", L"\\??\\" TMP_WOW_DIR),
#else
        REDIRECTION(L"\\??\\%SystemRoot%\\system32", L"\\??\\%SystemRoot%\\SysWOW64"),
#endif
        REDIRECTION(L"\\KnownDlls", L"\\KnownDlls32")
#undef  REDIRECTION
    };
    
    size_t i;

    for (i = 0; i < sizeof(Redirections) / sizeof(*Redirections); i++)
    {
        if (RedirectPath(&Redirections[i], attr))
        {
            return TRUE;
        }
    }

    return FALSE;
}

typedef struct _THREAD_BASIC_INFORMATION32
{
    LONG ExitStatus;
    ULONG TebBaseAddress;
    CLIENT_ID32 ClientId;
    ULONG AffinityMask;
    LONG Priority;
    LONG BasePriority;
} THREAD_BASIC_INFORMATION32, *PTHREAD_BASIC_INFORMATION32;

typedef struct _INITIAL_TEB32
{
    ULONG PreviousStackBase;
    ULONG PreviousStackLimit;
    ULONG StackBase;
    ULONG StackLimit;
    ULONG AllocatedStackBase;
} INITIAL_TEB32, *PINITIAL_TEB32;

typedef IO_STATUS_BLOCK32 *PIO_STATUS_BLOCK32;

/*
 * 32-bit APCs. The native APC routine is one of the two below; they run
 * the 32-bit routine on the thread when the native APC is delivered, i.e.
 * inside the alertable system call the 32-bit code is waiting in.
 *
 * A plain APC (NtQueueApcThread, NtSetTimer) keeps Windows' encoding of the
 * 32-bit routine in the high half of the first argument. An I/O APC is
 * called with the address of the IO_STATUS_BLOCK as its second argument,
 * which must be the caller's 32-bit block, so its context is a WOW64_IO_APC
 * that the routine frees once it has run.
 */
#ifndef _M_ARM64
VOID NTAPI Wow64ApcRoutine(ULONG_PTR Arg1, ULONG_PTR Arg2, ULONG_PTR Arg3);
VOID NTAPI Wow64IoApcRoutine(PVOID Context, PIO_STATUS_BLOCK IoStatusBlock, ULONG Reserved);
#endif

typedef struct _WOW64_IO_APC
{
    ULONG Routine;
    ULONG Context;
    ULONG IoStatusBlock;
} WOW64_IO_APC, *PWOW64_IO_APC;

static inline void *
apc_32to64(ULONG func)
{
#ifndef _M_ARM64
    return func ? (void *)Wow64ApcRoutine : NULL;
#else
    if (func)
        DPRINT1("Warning: WOW64 APCs are unimplemented\n");
    return NULL;
#endif
}

static inline void *
apc_param_32to64(ULONG func, ULONG context)
{
    if (!func)
        return ULongToPtr(context);
    return (void *)(ULONG_PTR)(((ULONG64)func << 32) | context);
}

static inline PIO_APC_ROUTINE
io_apc_32to64(ULONG func)
{
#ifndef _M_ARM64
    return func ? Wow64IoApcRoutine : NULL;
#else
    if (func)
        DPRINT1("Warning: WOW64 APCs are unimplemented\n");
    return NULL;
#endif
}

/* Without a routine the context is the 32-bit caller's own (an I/O
 * completion port value, say) and passes through unchanged. */
static inline void *
io_apc_param_32to64(ULONG func, ULONG context, const void *io32)
{
    PWOW64_IO_APC Apc;

    if (!func)
        return ULongToPtr(context);

    Apc = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Apc));
    if (!Apc)
        RtlRaiseStatus(STATUS_NO_MEMORY);
    Apc->Routine = func;
    Apc->Context = context;
    Apc->IoStatusBlock = PtrToUlong(io32);
    return Apc;
}

/* A call that fails with an error status queues no APC. */
static inline void
io_apc_done(ULONG func, void *param, NTSTATUS status)
{
    if (func && NT_ERROR(status))
        RtlFreeHeap(RtlGetProcessHeap(), 0, param);
}

static inline IO_STATUS_BLOCK *iosb_32to64( IO_STATUS_BLOCK *io, IO_STATUS_BLOCK32 *io32 )
{
    if (!io32) return NULL;
    io->Pointer = io32;
    return io;
}

/*
 * A call that completes synchronously fills the 64-bit block, so copy it.
 * One that goes asynchronous leaves it alone and has the kernel fill the
 * 32-bit block it names later on.
 */
static inline void put_iosb( IO_STATUS_BLOCK32 *io32, const IO_STATUS_BLOCK *io )
{
    if (io32 && io->Pointer != io32)
    {
        io32->Status = io->Status;
        io32->Information = (ULONG)io->Information;
    }
}

static BOOL is_process_wow64( HANDLE handle )
{
    ULONG_PTR info;

    if (handle == NtCurrentProcess()) return TRUE;
    if (NtQueryInformationProcess( handle, ProcessWow64Information, &info, sizeof(info), NULL ))
        return FALSE;
    return !!info;
}

static inline ULONG_PTR get_zero_bits( ULONG_PTR zero_bits )
{
    return zero_bits ? zero_bits : default_zero_bits;
}

static inline ULONG64 get_ulong64( UINT **args )
{
    ULONG64 ret;

    *args = (UINT *)(((ULONG_PTR)*args + args_alignment - 1) & ~(args_alignment - 1));
    ret = *(ULONG64 *)*args;
    *args += 2;
    return ret;
}

static inline void **addr_32to64( void **addr, ULONG *addr32 )
{
    if (!addr32) return NULL;
    *addr = ULongToPtr( *addr32 );
    return addr;
}

static inline SIZE_T *size_32to64( SIZE_T *size, ULONG *size32 )
{
    if (!size32) return NULL;
    *size = *size32;
    return size;
}

static inline UNICODE_STRING *unicode_str_32to64( UNICODE_STRING *str, const UNICODE_STRING32 *str32 )
{
    if (!str32) return NULL;
    str->Length = str32->Length;
    str->MaximumLength = str32->MaximumLength;
    str->Buffer = ULongToPtr( str32->Buffer );
    return str;
}

static inline CLIENT_ID *client_id_32to64( CLIENT_ID *id, const CLIENT_ID32 *id32 )
{
    if (!id32) return NULL;
    id->UniqueProcess = LongToHandle( id32->UniqueProcess );
    id->UniqueThread = LongToHandle( id32->UniqueThread );
    return id;
}

static inline SECURITY_DESCRIPTOR *secdesc_32to64( SECURITY_DESCRIPTOR *out, const SECURITY_DESCRIPTOR *in )
{
    /* relative descr has the same layout for 32 and 64 */
    const SECURITY_DESCRIPTOR_RELATIVE *sd = (const SECURITY_DESCRIPTOR_RELATIVE *)in;

    if (!in) return NULL;
    out->Revision = sd->Revision;
    out->Sbz1     = sd->Sbz1;
    out->Control  = sd->Control & ~SE_SELF_RELATIVE;
    if (sd->Control & SE_SELF_RELATIVE)
    {
        out->Owner = sd->Owner ? (PSID)((BYTE *)sd + sd->Owner) : NULL;
        out->Group = sd->Group ? (PSID)((BYTE *)sd + sd->Group) : NULL;
        out->Sacl = ((sd->Control & SE_SACL_PRESENT) && sd->Sacl) ? (PSID)((BYTE *)sd + sd->Sacl) : NULL;
        out->Dacl = ((sd->Control & SE_DACL_PRESENT) && sd->Dacl) ? (PSID)((BYTE *)sd + sd->Dacl) : NULL;
    }
    else
    {
        out->Owner = ULongToPtr( sd->Owner );
        out->Group = ULongToPtr( sd->Group );
        out->Sacl = (sd->Control & SE_SACL_PRESENT) ? ULongToPtr( sd->Sacl ) : NULL;
        out->Dacl = (sd->Control & SE_DACL_PRESENT) ? ULongToPtr( sd->Dacl ) : NULL;
    }
    return out;
}

static inline OBJECT_ATTRIBUTES *objattr_32to64( struct object_attr64 *out, const OBJECT_ATTRIBUTES32 *in )
{
    memset( out, 0, sizeof(*out) );
    if (!in) return NULL;
    if (in->Length != sizeof(*in)) return &out->attr;

    out->attr.Length = sizeof(out->attr);
    out->attr.RootDirectory = LongToHandle( in->RootDirectory );
    out->attr.Attributes = in->Attributes;
    out->attr.ObjectName = unicode_str_32to64( &out->str, ULongToPtr( in->ObjectName ));
    out->attr.SecurityQualityOfService = ULongToPtr( in->SecurityQualityOfService );
    out->attr.SecurityDescriptor = secdesc_32to64( &out->sd, ULongToPtr( in->SecurityDescriptor ));
    return &out->attr;
}

static inline OBJECT_ATTRIBUTES*
RosWow64RedirObjAttributes(struct object_attr64 *out,
                           const OBJECT_ATTRIBUTES32 *in)
{
    OBJECT_ATTRIBUTES *attr = objattr_32to64(out, in);

    if (attr)
    {
        GetFileRedirect(attr);
    }
    return attr;
}
 
#define objattr_32to64_redirect(out, in) RosWow64RedirObjAttributes(out, in)

#define FIXME_DECLARE_TMP_BUF1 \
    WCHAR tmpBuf[MAX_PATH]; \
    UNICODE_STRING tmpStr;\
    tmpStr.Buffer = tmpBuf;\
    tmpStr.Length = 0;\
    tmpStr.MaximumLength = sizeof(tmpBuf)\

static inline TOKEN_USER *token_user_32to64( TOKEN_USER *out, const TOKEN_USER32 *in )
{
    out->User.Sid = ULongToPtr( in->User.Sid );
    out->User.Attributes = in->User.Attributes;
    return out;
}

static inline TOKEN_OWNER *token_owner_32to64( TOKEN_OWNER *out, const TOKEN_OWNER32 *in )
{
    out->Owner = ULongToPtr( in->Owner );
    return out;
}

static inline TOKEN_PRIMARY_GROUP *token_primary_group_32to64( TOKEN_PRIMARY_GROUP *out, const TOKEN_PRIMARY_GROUP32 *in )
{
    out->PrimaryGroup = ULongToPtr( in->PrimaryGroup );
    return out;
}

static inline TOKEN_DEFAULT_DACL *token_default_dacl_32to64( TOKEN_DEFAULT_DACL *out, const TOKEN_DEFAULT_DACL32 *in )
{
    out->DefaultDacl = ULongToPtr( in->DefaultDacl );
    return out;
}

static inline void put_handle( ULONG *handle32, HANDLE handle )
{
    *handle32 = HandleToULong( handle );
}

static inline void put_addr( ULONG *addr32, void *addr )
{
    if (addr != (PVOID)(ULONG_PTR)PtrToUlong(addr))
        RtlRaiseStatus(STATUS_INTEGER_OVERFLOW);
    if (addr32) *addr32 = PtrToUlong( addr );
}

static inline void put_size( ULONG *size32, SIZE_T size )
{
    if (size32) *size32 = min( size, MAXDWORD );
}

static inline void put_client_id( CLIENT_ID32 *id32, const CLIENT_ID *id )
{
    if (!id32) return;
    id32->UniqueProcess = HandleToLong( id->UniqueProcess );
    id32->UniqueThread = HandleToLong( id->UniqueThread );
}

extern void put_section_image_info( SECTION_IMAGE_INFORMATION32 *info32,
                                    const SECTION_IMAGE_INFORMATION *info );
                                    
static void put_vm_counters( VM_COUNTERS_EX32 *info32, const VM_COUNTERS_EX *info,
                             ULONG size )
{
    info32->PeakVirtualSize            = info->PeakVirtualSize;
    info32->VirtualSize                = info->VirtualSize;
    info32->PageFaultCount             = info->PageFaultCount;
    info32->PeakWorkingSetSize         = info->PeakWorkingSetSize;
    info32->WorkingSetSize             = info->WorkingSetSize;
    info32->QuotaPeakPagedPoolUsage    = info->QuotaPeakPagedPoolUsage;
    info32->QuotaPagedPoolUsage        = info->QuotaPagedPoolUsage;
    info32->QuotaPeakNonPagedPoolUsage = info->QuotaPeakNonPagedPoolUsage;
    info32->QuotaNonPagedPoolUsage     = info->QuotaNonPagedPoolUsage;
    info32->PagefileUsage              = info->PagefileUsage;
    info32->PeakPagefileUsage          = info->PeakPagefileUsage;
    if (size == sizeof(VM_COUNTERS_EX32)) info32->PrivateUsage = info->PrivateUsage;
}

static 
PPORT_VIEW 
PortView32To64(PPORT_VIEW portView64, 
               PPORT_VIEW32 portView32)
{
    portView64->Length = sizeof(*portView64);
    portView64->SectionHandle = UlongToHandle(portView32->SectionHandle);
    portView64->SectionOffset = portView32->SectionOffset;
    portView64->ViewSize = portView32->ViewSize;
    portView64->ViewBase = UlongToPtr(portView32->ViewBase);
    portView64->ViewRemoteBase = UlongToPtr(portView32->ViewRemoteBase);
    
    return portView64;
}

static 
PREMOTE_PORT_VIEW 
RemotePortView32To64(PREMOTE_PORT_VIEW portView64,
                     PREMOTE_PORT_VIEW32 portView32)
{
    portView64->Length = sizeof(*portView64);
    portView64->ViewSize = portView32->ViewSize;
    portView64->ViewBase = UlongToPtr(portView32->ViewBase);
    
    return portView64;
}

static 
PPORT_VIEW32 
PortView64To32(PPORT_VIEW32 portView32, 
               PPORT_VIEW portView64)
{
    portView32->Length = sizeof(*portView32);
    portView32->SectionHandle = HandleToULong(portView64->SectionHandle);
    portView32->SectionOffset = portView64->SectionOffset;
    portView32->ViewSize = portView64->ViewSize;
    portView32->ViewBase = PtrToUlong(portView64->ViewBase);
    portView32->ViewRemoteBase = PtrToUlong(portView64->ViewRemoteBase);
    
    return portView32;
}

static 
PREMOTE_PORT_VIEW32 
RemotePortView64To32(PREMOTE_PORT_VIEW32 portView32, 
                     PREMOTE_PORT_VIEW portView64)
{
    portView32->Length = sizeof(*portView32);
    portView32->ViewSize = portView64->ViewSize;
    portView32->ViewBase = PtrToUlong(portView64->ViewBase);
    
    return portView32;
}

VOID
Wow64CopyContext32To64(PCONTEXT pContext,
                       PI386_CONTEXT pContext32);

VOID
Wow64CopyContext64To32(PI386_CONTEXT pContext32,
                       PCONTEXT pContext);

