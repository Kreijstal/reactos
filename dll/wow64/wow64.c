/*
 * Wine WOW64 ReactOS port 
 *
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         wow64.dll
 * FILE:            dll/wow64/wow64.c
 * PROGRAMMER:      Marcin Jabłoński
 */

#include "ros_wow64_private.h"
#include "sysfuncnum.h"
#include <ndk/rtlfuncs.h>
#include <pseh/pseh2.h>

//#define NDEBUG
#include <debug.h>

#include "entrypoint.h"
#ifdef _M_ARM64
#include "arm64/fex.h"
#endif

typedef MEMORY_BASIC_INFORMATION32 *PMEMORY_BASIC_INFORMATION32;

#ifndef _M_ARM64
/* PEB Data */
static ULONG_PTR FixmeProcessHeaps[100]; /* FIXME */
static BYTE UnicodeData[8192]; /* ??? */

static PNLSTABLEINFO32 UnicodeNlsTable = (PVOID)&UnicodeData;
static PCPTABLEINFO32 AnsiCpTable;
static PCPTABLEINFO32 OemCpTable;
#endif

static ANSI_STRING ImportLdrInitializeThunkStr = RTL_CONSTANT_STRING("LdrInitializeThunk");
static ANSI_STRING ImportUserExceptionDispatcherStr = RTL_CONSTANT_STRING("KiUserExceptionDispatcher");
static PVOID NtDll32 = NULL;

static UNICODE_STRING Kernel32Str;
static ANSI_STRING ImportBaseStr = RTL_CONSTANT_STRING("Base");

static WCHAR NtDll32Path[MAX_PATH];
static WCHAR Kernel32Path[MAX_PATH];

PVOID NtDll32LdrpRoutine = NULL;
PVOID NtDll32KiUserExceptionDispatcher = NULL;
PVOID NtDll32PopEntrySListFault = NULL;
PVOID NtDll32PopEntrySListResume = NULL;

#ifndef _M_ARM64
void SetupFs(ULONG_PTR segSelector);
void EnterApc32(PVOID pEnterCtx,
                SIZE_T cbCtxSize,
                PTEB NativeTeb,
                PVOID CpuArea);
void KiWow64SystemCall32(void);
ULONG Wow64CallFunction32(ULONG Function, PULONG Arguments, ULONG Count);
__declspec(dllexport) void WINAPI Wow64LdrpInitialize(PCONTEXT pContext);

/* The x87 state in the FSAVE layout of a 32-bit CONTEXT's FloatSave,
   from and to the FXSAVE layout. From Wine (dlls/wow64cpu, dlls/ntdll) */
static
VOID
Wow64FxsaveToFsave(PI386_FLOATING_SAVE_AREA Fpu,
                   const XMM_SAVE_AREA32 *Fpux)
{
    ULONG i, Tag, StackTop;

    Fpu->ControlWord = Fpux->ControlWord;
    Fpu->StatusWord = Fpux->StatusWord;
    Fpu->ErrorOffset = Fpux->ErrorOffset;
    Fpu->ErrorSelector = Fpux->ErrorSelector | ((ULONG)Fpux->ErrorOpcode << 16);
    Fpu->DataOffset = Fpux->DataOffset;
    Fpu->DataSelector = Fpux->DataSelector;
    Fpu->Cr0NpxState = Fpux->StatusWord | 0xFFFF0000;

    StackTop = (Fpux->StatusWord >> 11) & 7;
    Fpu->TagWord = 0xFFFF0000;
    for (i = 0; i < 8; i++)
    {
        RtlCopyMemory(&Fpu->RegisterArea[10 * i], &Fpux->FloatRegisters[i], 10);
        if (!(Fpux->TagWord & (1 << i)))
        {
            /* Empty */
            Tag = 3;
        }
        else
        {
            const M128A *Reg = &Fpux->FloatRegisters[(i - StackTop) & 7];

            if ((Reg->High & 0x7FFF) == 0x7FFF)
                Tag = 2; /* Special: exponent all ones */
            else if (!(Reg->High & 0x7FFF))
                Tag = Reg->Low ? 2 : 1; /* Denormal (special) or zero */
            else
                Tag = (Reg->Low >> 63) ? 0 : 2; /* Valid, or unnormal (special) */
        }
        Fpu->TagWord |= Tag << (2 * i);
    }
}

static
VOID
Wow64FsaveToFxsave(XMM_SAVE_AREA32 *Fpux,
                   const I386_FLOATING_SAVE_AREA *Fpu)
{
    ULONG i;

    Fpux->ControlWord = (USHORT)Fpu->ControlWord;
    Fpux->StatusWord = (USHORT)Fpu->StatusWord;
    Fpux->ErrorOffset = Fpu->ErrorOffset;
    Fpux->ErrorSelector = (USHORT)Fpu->ErrorSelector;
    Fpux->ErrorOpcode = (USHORT)(Fpu->ErrorSelector >> 16);
    Fpux->DataOffset = Fpu->DataOffset;
    Fpux->DataSelector = (USHORT)Fpu->DataSelector;
    Fpux->TagWord = 0;
    for (i = 0; i < 8; i++)
    {
        if (((Fpu->TagWord >> (i * 2)) & 3) != 3)
            Fpux->TagWord |= 1 << i;
        RtlCopyMemory(&Fpux->FloatRegisters[i], &Fpu->RegisterArea[10 * i], 10);
    }
}

/*
 * Build the native context of 32-bit code from its 32-bit context. Only
 * the floating point state the 32-bit context carries is taken over: the
 * FXSAVE image of WOW64_CONTEXT_EXTENDED_REGISTERS has the layout of the
 * native XMM_SAVE_AREA32, the FSAVE image of WOW64_CONTEXT_FLOATING_POINT
 * alone only gives the x87 part. Without either, the native context has no
 * CONTEXT_FLOATING_POINT, so NtContinue and the like leave the thread's
 * state alone; its FltSave still holds the initial state for those that
 * take a whole context.
 */
VOID
Wow64CopyContext32To64(PCONTEXT pContext,
                       PI386_CONTEXT pContext32)
{
    ULONG ContextFlags32 = pContext32->ContextFlags;

    RtlZeroMemory(pContext, sizeof(*pContext));
    pContext->ContextFlags = CONTEXT_AMD64 | CONTEXT_CONTROL | CONTEXT_INTEGER;
    pContext->Rip = pContext32->Eip;
    pContext->Rax = pContext32->Eax;
    pContext->Rbx = pContext32->Ebx;
    pContext->Rcx = pContext32->Ecx;
    pContext->Rdx = pContext32->Edx;
    pContext->Rsp = pContext32->Esp;
    pContext->Rbp = pContext32->Ebp;
    pContext->Rsi = pContext32->Esi;
    pContext->Rdi = pContext32->Edi;
    pContext->EFlags = pContext32->EFlags;
    /* Force compat-mode segments: 32-bit code runs under CS=0x23
       (KGDT64_R3_CMCODE|RPL_MASK), not whatever the 32-bit context had */
    pContext->SegCs = 0x23;
    pContext->SegDs = pContext32->SegDs;
    pContext->SegEs = pContext32->SegEs;
    pContext->SegFs = 0x53;
    pContext->SegGs = pContext32->SegGs;
    pContext->SegSs = 0x2B;

    /* What these hold while 32-bit code runs (EnterApc32), as on Windows */
    pContext->R12 = (ULONG_PTR)NtCurrentTeb();
    pContext->R13 = (ULONG_PTR)NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED];

    /* The initial state: x87 extended precision with all exceptions masked */
    pContext->FltSave.ControlWord = 0x27F;
    pContext->FltSave.MxCsr = INITIAL_MXCSR;
    pContext->FltSave.MxCsr_Mask = 0xFFFF;
    pContext->MxCsr = INITIAL_MXCSR;

    C_ASSERT(sizeof(pContext32->ExtendedRegisters) == sizeof(pContext->FltSave));
    if ((ContextFlags32 & WOW64_CONTEXT_EXTENDED_REGISTERS) == WOW64_CONTEXT_EXTENDED_REGISTERS)
    {
        RtlCopyMemory(&pContext->FltSave, pContext32->ExtendedRegisters, sizeof(pContext->FltSave));
        pContext->MxCsr = pContext->FltSave.MxCsr;
        pContext->ContextFlags |= CONTEXT_FLOATING_POINT;
    }
    else if ((ContextFlags32 & WOW64_CONTEXT_FLOATING_POINT) == WOW64_CONTEXT_FLOATING_POINT)
    {
        Wow64FsaveToFxsave(&pContext->FltSave, &pContext32->FloatSave);
        pContext->ContextFlags |= CONTEXT_FLOATING_POINT;
    }

    if ((ContextFlags32 & WOW64_CONTEXT_DEBUG_REGISTERS) == WOW64_CONTEXT_DEBUG_REGISTERS)
    {
        pContext->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        pContext->Dr0 = pContext32->Dr0;
        pContext->Dr1 = pContext32->Dr1;
        pContext->Dr2 = pContext32->Dr2;
        pContext->Dr3 = pContext32->Dr3;
        pContext->Dr6 = pContext32->Dr6;
        pContext->Dr7 = pContext32->Dr7;
    }
}

/* The 32-bit context of 32-bit code from its native context */
VOID
Wow64CopyContext64To32(PI386_CONTEXT pContext32,
                       PCONTEXT pContext)
{
    ULONG ContextFlags32 = WOW64_CONTEXT_i386;

    pContext32->Eip = pContext->Rip;
    pContext32->Eax = pContext->Rax;
    pContext32->Ebx = pContext->Rbx;
    pContext32->Ecx = pContext->Rcx;
    pContext32->Edx = pContext->Rdx;
    pContext32->Esi = pContext->Rsi;
    pContext32->Edi = pContext->Rdi;
    pContext32->Ebp = pContext->Rbp;
    pContext32->Esp = pContext->Rsp;
    pContext32->SegCs = pContext->SegCs;
    pContext32->SegDs = pContext->SegDs;
    pContext32->SegEs = pContext->SegEs;
    pContext32->SegFs = pContext->SegFs;
    pContext32->SegGs = pContext->SegGs;
    pContext32->SegSs = pContext->SegSs;
    pContext32->EFlags = pContext->EFlags;

    if ((pContext->ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL)
        ContextFlags32 |= WOW64_CONTEXT_CONTROL;
    if ((pContext->ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER)
        ContextFlags32 |= WOW64_CONTEXT_INTEGER;
    if ((pContext->ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS)
        ContextFlags32 |= WOW64_CONTEXT_SEGMENTS;

    if ((pContext->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
    {
        XMM_SAVE_AREA32 FltSave = pContext->FltSave;

        /* The native context keeps MXCSR outside of its FXSAVE area too */
        FltSave.MxCsr = pContext->MxCsr;
        RtlCopyMemory(pContext32->ExtendedRegisters, &FltSave, sizeof(pContext32->ExtendedRegisters));
        Wow64FxsaveToFsave(&pContext32->FloatSave, &FltSave);
        ContextFlags32 |= WOW64_CONTEXT_FLOATING_POINT | WOW64_CONTEXT_EXTENDED_REGISTERS;
    }

    if ((pContext->ContextFlags & CONTEXT_DEBUG_REGISTERS) == CONTEXT_DEBUG_REGISTERS)
    {
        pContext32->Dr0 = pContext->Dr0;
        pContext32->Dr1 = pContext->Dr1;
        pContext32->Dr2 = pContext->Dr2;
        pContext32->Dr3 = pContext->Dr3;
        pContext32->Dr6 = pContext->Dr6;
        pContext32->Dr7 = pContext->Dr7;
        ContextFlags32 |= WOW64_CONTEXT_DEBUG_REGISTERS;
    }

    pContext32->ContextFlags = ContextFlags32;
}

/* From wine/dlls/ntdll/unix/env.c */
#endif

static inline void dup_unicode_string( const UNICODE_STRING *src, WCHAR **dst, UNICODE_STRING32 *str )
{
    if (!src->Buffer) return;
    str->Buffer = PtrToUlong( *dst );
    str->Length = src->Length;
    str->MaximumLength = src->MaximumLength;
    memcpy( *dst, src->Buffer, src->MaximumLength );
    *dst += (src->MaximumLength + 1) / sizeof(WCHAR);
}

/* Case-insensitive test that an environment entry "NAME=VALUE" has the given NAME. */
static inline BOOLEAN wow64_env_name_is( const WCHAR *entry, const WCHAR *name )
{
    while (*name)
    {
        WCHAR a = *entry++, b = *name++;
        if (a >= L'a' && a <= L'z') a = (WCHAR)(a - (L'a' - L'A'));
        if (b >= L'a' && b <= L'z') b = (WCHAR)(b - (L'a' - L'A'));
        if (a != b) return FALSE;
    }
    return *entry == L'=';
}

/* The value of NAME in an environment block, or NULL. */
static const WCHAR *wow64_env_get( const WCHAR *env, const WCHAR *name )
{
    if (!env) return NULL;
    for (; *env; env += wcslen( env ) + 1)
    {
        if (wow64_env_name_is( env, name )) return env + wcslen( name ) + 1;
    }
    return NULL;
}

/* Append "NAME=VALUE" to an environment block being built. */
static WCHAR *wow64_env_put( WCHAR *out, const WCHAR *name, const WCHAR *value )
{
    SIZE_T len = wcslen( name );

    memcpy( out, name, len * sizeof(WCHAR) );
    out += len;
    *out++ = L'=';
    len = wcslen( value ) + 1;
    memcpy( out, value, len * sizeof(WCHAR) );
    return out + len;
}

static void *build_wow64_parameters( const RTL_USER_PROCESS_PARAMETERS *params )
{
    RTL_USER_PROCESS_PARAMETERS32 *wow64_params = NULL;

    NTSTATUS status;
    WCHAR *dst;
    SIZE_T size = (sizeof(*wow64_params)
                   + params->CurrentDirectory.DosPath.MaximumLength
                   + params->DllPath.MaximumLength
                   + params->ImagePathName.MaximumLength
                   + params->CommandLine.MaximumLength
                   + params->WindowTitle.MaximumLength
                   + params->DesktopInfo.MaximumLength
                   + params->ShellInfo.MaximumLength
                   + ((params->RuntimeData.MaximumLength + 1) & ~1));

    status = NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&wow64_params, 32, &size,
                                      MEM_COMMIT, PAGE_READWRITE );
    if (!NT_SUCCESS(status)) return NULL;

    wow64_params->MaximumLength   = size;
    wow64_params->Length          = size;
    wow64_params->Flags           = params->Flags;
    wow64_params->DebugFlags      = params->DebugFlags;
    wow64_params->ConsoleHandle   = HandleToULong( params->ConsoleHandle );
    wow64_params->ConsoleFlags    = params->ConsoleFlags;
    wow64_params->StandardInput   = HandleToULong( params->StandardInput );
    wow64_params->StandardOutput  = HandleToULong( params->StandardOutput );
    wow64_params->StandardError   = HandleToULong( params->StandardError );
    wow64_params->StartingX       = params->StartingX;
    wow64_params->StartingY       = params->StartingY;
    wow64_params->CountX          = params->CountX;
    wow64_params->CountY          = params->CountY;
    wow64_params->CountCharsX     = params->CountCharsX;
    wow64_params->CountCharsY     = params->CountCharsY;
    wow64_params->FillAttribute   = params->FillAttribute;
    wow64_params->WindowFlags     = params->WindowFlags;
    wow64_params->ShowWindowFlags = params->ShowWindowFlags;

    dst = (WCHAR *)(wow64_params + 1);
    dup_unicode_string( &params->CurrentDirectory.DosPath, &dst, &wow64_params->CurrentDirectory.DosPath );
    dup_unicode_string( &params->DllPath, &dst, &wow64_params->DllPath );
    dup_unicode_string( &params->ImagePathName, &dst, &wow64_params->ImagePathName );
    dup_unicode_string( &params->CommandLine, &dst, &wow64_params->CommandLine );
    dup_unicode_string( &params->WindowTitle, &dst, &wow64_params->WindowTitle );
    dup_unicode_string( &params->DesktopInfo, &dst, &wow64_params->DesktopInfo );
    dup_unicode_string( &params->ShellInfo, &dst, &wow64_params->ShellInfo );
    dup_unicode_string( &params->RuntimeData, &dst, &wow64_params->RuntimeData );
    
    DPRINT1("WOW64: Converting native process parameters for image '%wZ', command line '%wZ'\n", 
            &params->ImagePathName, 
            &params->CommandLine);

    /*
     * Build a private, low-4GB copy of the environment block for the 32-bit
     * process.  The native (64-bit) block may live above 4GB (PtrToUlong would
     * truncate it) and must not be mutated for the 64-bit side.  While copying,
     * apply the WoW64 overrides a 32-bit process sees on Windows:
     * PROCESSOR_ARCHITECTURE=x86 plus PROCESSOR_ARCHITEW6432=AMD64, and the
     * 32-bit Program Files locations in ProgramFiles and CommonProgramFiles
     * (ProgramW6432/CommonProgramW6432 keep the 64-bit ones).  wow64.dll only
     * runs inside a WoW64 process, so native 64-bit processes never reach this.
     * A 32-bit parent hands its children the native form back (kernel32).
     */
    {
#ifdef _M_ARM64
        static const WCHAR Arch64Entry[] = L"PROCESSOR_ARCHITEW6432=ARM64";
#else
        static const WCHAR Arch64Entry[] = L"PROCESSOR_ARCHITEW6432=AMD64";
#endif
        struct
        {
            const WCHAR *name;
            const WCHAR *value;
            BOOLEAN done;
        } overrides[3];
        WCHAR *envSrc = params->Environment;
        WCHAR *envDst = NULL;
        WCHAR *out;
        SIZE_T srcChars = 1, envSize, extraChars;
        ULONG i;

        overrides[0].name = L"PROCESSOR_ARCHITECTURE";
        overrides[0].value = L"x86";
        overrides[1].name = L"ProgramFiles";
        overrides[1].value = wow64_env_get( envSrc, L"ProgramFiles(x86)" );
        overrides[2].name = L"CommonProgramFiles";
        overrides[2].value = wow64_env_get( envSrc, L"CommonProgramFiles(x86)" );

        if (envSrc)
        {
            WCHAR *p = envSrc;
            while (*p) p += wcslen( p ) + 1;
            srcChars = (SIZE_T)(p - envSrc) + 1;   /* incl. final terminating NUL */
        }

        extraChars = sizeof(Arch64Entry) / sizeof(WCHAR);
        for (i = 0; i < ARRAYSIZE(overrides); i++)
        {
            overrides[i].done = FALSE;
            if (overrides[i].value)
                extraChars += wcslen( overrides[i].name ) + 1 + wcslen( overrides[i].value ) + 1;
        }

        envSize = (srcChars + extraChars + 1) * sizeof(WCHAR);
        status = NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&envDst, 32, &envSize,
                                          MEM_COMMIT, PAGE_READWRITE );
        if (!NT_SUCCESS(status)) return NULL;

        out = envDst;
        if (envSrc)
        {
            WCHAR *p = envSrc;
            while (*p)
            {
                SIZE_T len = wcslen( p );

                for (i = 0; i < ARRAYSIZE(overrides); i++)
                {
                    if (overrides[i].value && wow64_env_name_is( p, overrides[i].name )) break;
                }

                if (i < ARRAYSIZE(overrides))
                {
                    if (!overrides[i].done)
                        out = wow64_env_put( out, overrides[i].name, overrides[i].value );
                    overrides[i].done = TRUE;
                }
                else if (wow64_env_name_is( p, L"PROCESSOR_ARCHITEW6432" ))
                {
                    /* Drop any inherited value; re-added canonically below. */
                }
                else
                {
                    memcpy( out, p, (len + 1) * sizeof(WCHAR) );
                    out += len + 1;
                }
                p += len + 1;
            }
        }
        for (i = 0; i < ARRAYSIZE(overrides); i++)
        {
            if (overrides[i].value && !overrides[i].done)
                out = wow64_env_put( out, overrides[i].name, overrides[i].value );
        }
        memcpy( out, Arch64Entry, sizeof(Arch64Entry) );
        out += sizeof(Arch64Entry) / sizeof(WCHAR);
        *out++ = UNICODE_NULL;                     /* final block terminator */

        wow64_params->Environment = PtrToUlong( envDst );
        wow64_params->EnvironmentSize = (ULONG)((out - envDst) * sizeof(WCHAR));
    }

    return wow64_params;
}

/* The checks a query or set information call makes on its buffer, in their order */
static
NTSTATUS
Wow64CheckBuffer(PVOID Information,
                 ULONG Length,
                 ULONG ExpectedLength,
                 ULONG Alignment)
{
    if (Length != ExpectedLength)
        return STATUS_INFO_LENGTH_MISMATCH;
    if ((ULONG_PTR)Information & (Alignment - 1))
        return STATUS_DATATYPE_MISALIGNMENT;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI wow64_NtQueryInformationProcess( UINT *args )
{
    HANDLE handle = get_handle( &args );
    PROCESSINFOCLASS class = get_ulong( &args );
    void *ptr = get_ptr( &args );
    ULONG len = get_ulong( &args );
    ULONG *retlen = get_ptr( &args );

    NTSTATUS status;

    /* As natively, a fixed-size class checks the length first, then the
       alignment, and says nothing about the length it wants */
    switch (class)
    {
    case ProcessBasicInformation:  /* PROCESS_BASIC_INFORMATION */
        status = Wow64CheckBuffer( ptr, len, sizeof(PROCESS_BASIC_INFORMATION32), sizeof(ULONG) );
        if (!status)
        {
            PROCESS_BASIC_INFORMATION info;
            PROCESS_BASIC_INFORMATION32 *info32 = ptr;

            if (!(status = NtQueryInformationProcess( handle, class, &info, sizeof(info), NULL )))
            {
                if (is_process_wow64( handle ))
                    info32->PebBaseAddress = PtrToUlong( info.PebBaseAddress ) + 0x1000;
                else
                    info32->PebBaseAddress = 0;
                info32->ExitStatus = info.ExitStatus;
                info32->AffinityMask = info.AffinityMask;
                info32->BasePriority = info.BasePriority;
                info32->UniqueProcessId = info.UniqueProcessId;
                info32->InheritedFromUniqueProcessId = info.InheritedFromUniqueProcessId;
                if (retlen) *retlen = sizeof(*info32);
            }
        }
        return status;

    case ProcessIoCounters:  /* IO_COUNTERS */
    case ProcessTimes:  /* KERNEL_USER_TIMES */
    case ProcessDefaultHardErrorMode:  /* ULONG */
    case ProcessPriorityClass:  /* PROCESS_PRIORITY_CLASS */
    case ProcessHandleCount:  /* ULONG */
    case ProcessSessionInformation:  /* ULONG */
    case ProcessDebugFlags:  /* ULONG */
    case ProcessExecuteFlags:  /* ULONG */
    case ProcessCookie:  /* ULONG */
    case ProcessCycleTime:  /* PROCESS_CYCLE_TIME_INFORMATION */
#ifdef __REACTOS__
    case ProcessDeviceMap:
    case ProcessBreakOnTermination:
    case ProcessPriorityBoost:  /* ULONG */
    case ProcessWx86Information:  /* ULONG */
    case ProcessLUIDDeviceMapsEnabled:  /* ULONG */
    case ProcessIoPriority:  /* IO_PRIORITY_HINT */
    case ProcessPagePriority:  /* PAGE_PRIORITY_INFORMATION */
    case ProcessAffinityUpdateMode:  /* ULONG */
    case ProcessMemoryAllocationMode:  /* ULONG */
    case ProcessMitigationPolicy:  /* PROCESS_MITIGATION_POLICY_INFORMATION */
    case ProcessHandleTable:  /* ULONGs */
    case ProcessPowerThrottlingState:  /* PROCESS_POWER_THROTTLING_STATE */
    case ProcessLdtInformation:  /* PROCESS_LDT_INFORMATION */
#endif
        return NtQueryInformationProcess( handle, class, ptr, len, retlen );

    case ProcessQuotaLimits:  /* QUOTA_LIMITS */
        if (len == sizeof(QUOTA_LIMITS_EX32))
        {
            QUOTA_LIMITS_EX info;
            QUOTA_LIMITS_EX32 *info32 = ptr;

            status = Wow64CheckBuffer( ptr, len, len, sizeof(ULONG) );
            if (!status && !(status = NtQueryInformationProcess( handle, class, &info, sizeof(info), NULL )))
            {
                info32->PagedPoolLimit        = info.PagedPoolLimit;
                info32->NonPagedPoolLimit     = info.NonPagedPoolLimit;
                info32->MinimumWorkingSetSize = info.MinimumWorkingSetSize;
                info32->MaximumWorkingSetSize = info.MaximumWorkingSetSize;
                info32->PagefileLimit         = info.PagefileLimit;
                info32->TimeLimit             = info.TimeLimit;
                info32->WorkingSetLimit       = 0;
                info32->Reserved2             = 0;
                info32->Reserved3             = 0;
                info32->Reserved4             = 0;
                info32->Flags                 = info.Flags;
                info32->CpuRateLimit          = info.CpuRateLimit.RateData;
                if (retlen) *retlen = len;
            }
            return status;
        }
        status = Wow64CheckBuffer( ptr, len, sizeof(QUOTA_LIMITS32), sizeof(ULONG) );
        if (!status)
        {
            QUOTA_LIMITS info;
            QUOTA_LIMITS32 *info32 = ptr;

            if (!(status = NtQueryInformationProcess( handle, class, &info, sizeof(info), NULL )))
            {
                info32->PagedPoolLimit        = info.PagedPoolLimit;
                info32->NonPagedPoolLimit     = info.NonPagedPoolLimit;
                info32->MinimumWorkingSetSize = info.MinimumWorkingSetSize;
                info32->MaximumWorkingSetSize = info.MaximumWorkingSetSize;
                info32->PagefileLimit         = info.PagefileLimit;
                info32->TimeLimit             = info.TimeLimit;
                if (retlen) *retlen = len;
            }
        }
        return status;

    case ProcessVmCounters:  /* VM_COUNTERS_EX */
        if (len == sizeof(VM_COUNTERS32) || len == sizeof(VM_COUNTERS_EX32))
        {
            VM_COUNTERS_EX info;
            VM_COUNTERS_EX32 *info32 = ptr;

            status = Wow64CheckBuffer( ptr, len, len, sizeof(ULONG) );
            if (!status && !(status = NtQueryInformationProcess( handle, class, &info, sizeof(info), NULL )))
            {
                put_vm_counters( info32, &info, len );
                if (retlen) *retlen = len;
            }
            return status;
        }
        return STATUS_INFO_LENGTH_MISMATCH;

    case ProcessDebugPort:  /* ULONG_PTR */
    case ProcessAffinityMask:  /* ULONG_PTR */
    case ProcessWow64Information:  /* ULONG_PTR */
    case ProcessDebugObjectHandle:  /* HANDLE */
        status = Wow64CheckBuffer( ptr, len, sizeof(ULONG), sizeof(ULONG) );
        if (!status)
        {
            ULONG_PTR data;

            if (!(status = NtQueryInformationProcess( handle, class, &data, sizeof(data), NULL )))
            {
                *(ULONG *)ptr = data;
                if (retlen) *retlen = sizeof(ULONG);
            }
            else if (status == STATUS_PORT_NOT_SET)
            {
                *(ULONG *)ptr = 0;
                if (retlen) *retlen = sizeof(ULONG);
            }
        }
        return status;

    case ProcessImageFileName:
    case ProcessImageFileNameWin32:  /* UNICODE_STRING + string */
        {
            ULONG retsize = 0, size = len + sizeof(UNICODE_STRING) - sizeof(UNICODE_STRING32);
            UNICODE_STRING *str = Wow64AllocateTemp( size );
            UNICODE_STRING32 *str32 = ptr;

            if (!str)
                return STATUS_NO_MEMORY;
            if ((ULONG_PTR)ptr & (sizeof(ULONG) - 1))
                return STATUS_DATATYPE_MISALIGNMENT;

            if (!(status = NtQueryInformationProcess( handle, class, str, size, &retsize )))
            {
                str32->Length = str->Length;
                str32->MaximumLength = str->MaximumLength;
                str32->Buffer = PtrToUlong( str32 + 1 );
                memcpy( str32 + 1, str->Buffer, str->MaximumLength );
            }
            if (retlen && retsize) *retlen = retsize + sizeof(UNICODE_STRING32) - sizeof(UNICODE_STRING);
            return status;
        }

    case ProcessImageInformation:  /* SECTION_IMAGE_INFORMATION */
        status = Wow64CheckBuffer( ptr, len, sizeof(SECTION_IMAGE_INFORMATION32), sizeof(ULONG) );
        if (!status)
        {
            SECTION_IMAGE_INFORMATION info;
            SECTION_IMAGE_INFORMATION32 *info32 = ptr;

            if (!(status = NtQueryInformationProcess( handle, class, &info, sizeof(info), NULL )))
            {
                put_section_image_info( info32, &info );
                if (retlen) *retlen = sizeof(*info32);
            }
        }
        return status;

#ifdef __REACTOS__
    case ProcessHandleInformation:  /* PROCESS_HANDLE_SNAPSHOT_INFORMATION */
        {
            const ULONG header = FIELD_OFFSET( PROCESS_HANDLE_SNAPSHOT_INFORMATION, Handles );
            const ULONG header32 = FIELD_OFFSET( PROCESS_HANDLE_SNAPSHOT_INFORMATION32, Handles );
            PROCESS_HANDLE_SNAPSHOT_INFORMATION *info;
            PROCESS_HANDLE_SNAPSHOT_INFORMATION32 *info32 = ptr;
            ULONG i, count = 0, size = 0, retsize = 0;

            if ((ULONG_PTR)ptr & (sizeof(ULONG) - 1))
                return STATUS_DATATYPE_MISALIGNMENT;

            /* As many handles as the 32-bit buffer has room for. A process
               cannot have more than 2^24. */
            if (len >= header32)
            {
                count = min( (len - header32) / sizeof(info32->Handles[0]), 1 << 24 );
                size = header + count * sizeof(info->Handles[0]);
            }
            if (!(info = Wow64AllocateTemp( max( size, header ))))
                return STATUS_NO_MEMORY;

            if (!(status = NtQueryInformationProcess( handle, class, info, size, &retsize )))
            {
                info32->NumberOfHandles = info->NumberOfHandles;
                info32->Reserved = 0;
                for (i = 0; i < info->NumberOfHandles; i++)
                {
                    info32->Handles[i].HandleValue = HandleToULong( info->Handles[i].HandleValue );
                    info32->Handles[i].HandleCount = info->Handles[i].HandleCount;
                    info32->Handles[i].PointerCount = info->Handles[i].PointerCount;
                    info32->Handles[i].GrantedAccess = info->Handles[i].GrantedAccess;
                    info32->Handles[i].ObjectTypeIndex = info->Handles[i].ObjectTypeIndex;
                    info32->Handles[i].HandleAttributes = info->Handles[i].HandleAttributes;
                    info32->Handles[i].Reserved = info->Handles[i].Reserved;
                }
            }
            if (retlen && retsize >= header)
                *retlen = header32 + (retsize - header) / sizeof(info->Handles[0]) * sizeof(info32->Handles[0]);
            return status;
        }
#else
    case ProcessWineLdtCopy:
        return STATUS_NOT_IMPLEMENTED;
#endif
    default:
        FIXME( "unsupported class %u\n", class );
        return STATUS_INVALID_INFO_CLASS;
    }
}

static
NTSTATUS 
Wow64WinHandler(ULONG syscallNum, 
                UINT* pArgs)
{
    ANSI_STRING ImportStr = RTL_CONSTANT_STRING("sdwhwin32");
    static PSYSTEM_SERVICE_TABLE pServiceTable = NULL; 
    static PVOID Wow64WinDll = NULL;
    UNICODE_STRING Wow64WinDllStr = RTL_CONSTANT_STRING(L"wow64win.dll");
    NTSTATUS Status;
        
    ULONG_PTR *HandlerTable = NULL;
    NTSTATUS (*Service)(UINT* pArgs) = NULL;
    
    static const char* mapping[] = 
    {
#define SVC_(name, argc) ""#name ,
#include "../../../win32ss/w32ksvc32.h"   
#undef SVC_
    };
    
    /* Make sure wow64win.dll is loaded. */
    if (pServiceTable == NULL)
    {
        Status = LdrLoadDll(NULL, 0, &Wow64WinDllStr, &Wow64WinDll);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("Couldn't load wow64win.dll.\n");
            return Status;
        }
        
        Status = LdrGetProcedureAddress(Wow64WinDll, 
                                        &ImportStr,
                                        0, 
                                        (PVOID*)&pServiceTable);
        if (!NT_SUCCESS(Status)) 
        {
            DPRINT1("Couldn't find %hs in wow64win.dll.\n", ImportStr.Buffer);
            ASSERT(FALSE);
        }
        
        DPRINT1("Loaded service table %p from %p.\n", pServiceTable, Wow64WinDll);
    }
    
    HandlerTable = pServiceTable->ServiceTable;
    if (HandlerTable == NULL)
    {
        DPRINT1("Wow64Win service table is empty.\n");
        return STATUS_NOT_IMPLEMENTED;
    }

    if (syscallNum >= pServiceTable->ServiceLimit)
    {
        DPRINT1("Wow64Win service %lX out of range (limit %Iu).\n",
                syscallNum, pServiceTable->ServiceLimit);
        return STATUS_INVALID_SYSTEM_SERVICE;
    }

    if (HandlerTable[syscallNum] == 0)
    {
        DPRINT1("Wow64Win service table doesn't define service %lX:%s.\n",
                syscallNum, mapping[syscallNum]);
        return STATUS_NOT_IMPLEMENTED;
    }

#if 0
    if (pServiceTable->ArgumentTable != NULL)
    {
        if (pServiceTable->ArgumentTable[syscallNum] != numArgs)
        {
            DPRINT1("WARNING: Wow64Win service expects a different number of "
                    "arguments than %d for %lX:%s.\n", 
                    numArgs, syscallNum, mapping[syscallNum]);
        }
    }
#endif
    
    Service = (PVOID)HandlerTable[syscallNum];

    /* Win32k reports errors in the last error value of the native TEB, the
       32-bit code looks for them in its own one */
    NtCurrentTeb()->LastErrorValue = NtCurrentTeb32()->LastErrorValue;
    Status = Service(pArgs);
    NtCurrentTeb32()->LastErrorValue = NtCurrentTeb()->LastErrorValue;
    return Status;
}

static
NTSTATUS
Wow64DispatchSystemService(ULONG syscallNum,
                           UINT* pArgs)
{
    NTSTATUS status;

    static const char* mapping[] = 
    {
#define SVC_(name, argc) ""#name ,
#define SVC_WRAP_(name, argc) ""#name ,
#include "../../../ntoskrnl/include/sysfuncs.h"   
#undef SVC_WRAP_
#undef SVC_
    };
    
    status = STATUS_NOT_IMPLEMENTED;

#if 0
    if (syscallNum < sizeof(mapping) / sizeof(*mapping))
    {
        DPRINT1("[Syscall %lX:%hs]\n", syscallNum, mapping[syscallNum]);
    }
#endif
    
    switch (syscallNum)
    {
        /* file.c */
        WINE_WOW_IMPL_CASE(CancelIoFile);
        WINE_WOW_IMPL_CASE(CreateFile);
        WINE_WOW_IMPL_CASE(CreateMailslotFile);
        WINE_WOW_IMPL_CASE(CreateNamedPipeFile);
        WINE_WOW_IMPL_CASE(CreatePagingFile);
        WINE_WOW_IMPL_CASE(DeleteFile);
        WINE_WOW_IMPL_CASE(DeviceIoControlFile);
        WINE_WOW_IMPL_CASE(FlushBuffersFile);
        WINE_WOW_IMPL_CASE(FsControlFile);
        WINE_WOW_IMPL_CASE(LockFile);
        WINE_WOW_IMPL_CASE(NotifyChangeDirectoryFile);
        WINE_WOW_IMPL_CASE(OpenFile);
        WINE_WOW_IMPL_CASE(QueryAttributesFile);
        WINE_WOW_IMPL_CASE(QueryDirectoryFile);
        WINE_WOW_IMPL_CASE(QueryEaFile);
        WINE_WOW_IMPL_CASE(QueryFullAttributesFile);
        WINE_WOW_IMPL_CASE(QueryInformationFile);
        WINE_WOW_IMPL_CASE(QueryVolumeInformationFile);
        WINE_WOW_IMPL_CASE(ReadFile);
        WINE_WOW_IMPL_CASE(ReadFileScatter);
        WINE_WOW_IMPL_CASE(RemoveIoCompletion);
        WINE_WOW_IMPL_CASE(SetEaFile);
        WINE_WOW_IMPL_CASE(SetInformationFile);
        WINE_WOW_IMPL_CASE(SetVolumeInformationFile);
        WINE_WOW_IMPL_CASE(UnlockFile);
        WINE_WOW_IMPL_CASE(WriteFile);
        WINE_WOW_IMPL_CASE(WriteFileGather);
        WINE_WOW_IMPL_CASE(CancelIoFileEx);
        WINE_WOW_IMPL_CASE(RemoveIoCompletionEx);
        
        /* registry.c */
        WINE_WOW_IMPL_CASE(QuerySystemInformation);
#if (NTDDI_VERSION >= NTDDI_WIN7) /* in sysfuncs.h only from Win7 */
        WINE_WOW_IMPL_CASE(QuerySystemInformationEx);
#endif
        WINE_WOW_IMPL_CASE(OpenKey);
        WINE_WOW_IMPL_CASE(QueryValueKey);
        WINE_WOW_IMPL_CASE(QueryKey);
        WINE_WOW_IMPL_CASE(DeleteValueKey);
        WINE_WOW_IMPL_CASE(CreateKey);
        WINE_WOW_IMPL_CASE(DeleteKey);
        WINE_WOW_IMPL_CASE(EnumerateKey);
        WINE_WOW_IMPL_CASE(EnumerateValueKey);
        WINE_WOW_IMPL_CASE(SetValueKey);
        WINE_WOW_IMPL_CASE(FlushKey);
        WINE_WOW_IMPL_CASE(LoadKey);
        WINE_WOW_IMPL_CASE(LoadKey2);
        WINE_WOW_IMPL_CASE(LoadKeyEx);
        WINE_WOW_IMPL_CASE(NotifyChangeKey);
        WINE_WOW_IMPL_CASE(NotifyChangeMultipleKeys);
#if (NTDDI_VERSION >= NTDDI_WIN7) /* in sysfuncs.h only from Win7 */
        WINE_WOW_IMPL_CASE(OpenKeyEx);
#endif
        WINE_WOW_IMPL_CASE(RenameKey);
        WINE_WOW_IMPL_CASE(ReplaceKey);
        WINE_WOW_IMPL_CASE(RestoreKey);
        WINE_WOW_IMPL_CASE(SaveKey);
        WINE_WOW_IMPL_CASE(SetInformationKey);
        WINE_WOW_IMPL_CASE(UnloadKey);

        /* security.c */
        WINE_WOW_IMPL_CASE(AccessCheck);
        WINE_WOW_IMPL_CASE(AdjustGroupsToken);
        WINE_WOW_IMPL_CASE(AdjustPrivilegesToken);
        WINE_WOW_IMPL_CASE(CreateToken);
        WINE_WOW_IMPL_CASE(FilterToken);
        WINE_WOW_IMPL_CASE(DuplicateToken);
        WINE_WOW_IMPL_CASE(CompareTokens);
        WINE_WOW_IMPL_CASE(ImpersonateAnonymousToken);
        WINE_WOW_IMPL_CASE(OpenProcessToken);
        WINE_WOW_IMPL_CASE(OpenProcessTokenEx);
        WINE_WOW_IMPL_CASE(OpenThreadToken);
        WINE_WOW_IMPL_CASE(OpenThreadTokenEx);
        WINE_WOW_IMPL_CASE(PrivilegeCheck);
        WINE_WOW_IMPL_CASE(QueryInformationToken);
        WINE_WOW_IMPL_CASE(QuerySecurityObject);
        WINE_WOW_IMPL_CASE(SetInformationToken);
        WINE_WOW_IMPL_CASE(SetSecurityObject);

        /* system.c */
        WINE_WOW_IMPL_CASE(PowerInformation);
        WINE_WOW_IMPL_CASE(QuerySystemEnvironmentValue);
        WINE_WOW_IMPL_CASE(QuerySystemEnvironmentValueEx);
        WINE_WOW_IMPL_CASE(LoadDriver);
        WINE_WOW_IMPL_CASE(DisplayString);
        WINE_WOW_IMPL_CASE(InitiatePowerAction);
        WINE_WOW_IMPL_CASE(QuerySystemTime);
        WINE_WOW_IMPL_CASE(RaiseHardError);
        WINE_WOW_IMPL_CASE(SetIntervalProfile);
        WINE_WOW_IMPL_CASE(ShutdownSystem);
        WINE_WOW_IMPL_CASE(SetSystemInformation);
        WINE_WOW_IMPL_CASE(SetSystemTime);
        WINE_WOW_IMPL_CASE(SystemDebugControl);
        WINE_WOW_IMPL_CASE(UnloadDriver);
        
        /* sync.c */
        WINE_WOW_IMPL_CASE(CancelTimer);
        WINE_WOW_IMPL_CASE(ClearEvent);
        WINE_WOW_IMPL_CASE(CompleteConnectPort);
        WINE_WOW_IMPL_CASE(CreateDebugObject);
        WINE_WOW_IMPL_CASE(CreateDirectoryObject);
        WINE_WOW_IMPL_CASE(CreateEvent);
        WINE_WOW_IMPL_CASE(CreateIoCompletion);
        WINE_WOW_IMPL_CASE(CreateJobObject);
        WINE_WOW_IMPL_CASE(CreateKeyedEvent);
        WINE_WOW_IMPL_CASE(CreateMutant);
        WINE_WOW_IMPL_CASE(CreatePort);
        WINE_WOW_IMPL_CASE(CreateSection);
        WINE_WOW_IMPL_CASE(CreateSemaphore);
        WINE_WOW_IMPL_CASE(CreateSymbolicLinkObject);
        WINE_WOW_IMPL_CASE(CreateTimer);
        WINE_WOW_IMPL_CASE(DebugContinue);
        WINE_WOW_IMPL_CASE(DelayExecution);
        WINE_WOW_IMPL_CASE(DuplicateObject);
        WINE_WOW_IMPL_CASE(MakePermanentObject);
        WINE_WOW_IMPL_CASE(MakeTemporaryObject);
        WINE_WOW_IMPL_CASE(OpenDirectoryObject);
        WINE_WOW_IMPL_CASE(OpenEvent);
        WINE_WOW_IMPL_CASE(OpenIoCompletion);
        WINE_WOW_IMPL_CASE(OpenJobObject);
        WINE_WOW_IMPL_CASE(OpenKeyedEvent);
        WINE_WOW_IMPL_CASE(OpenMutant);
        WINE_WOW_IMPL_CASE(OpenSection);
        WINE_WOW_IMPL_CASE(OpenSemaphore);
        WINE_WOW_IMPL_CASE(OpenSymbolicLinkObject);
        WINE_WOW_IMPL_CASE(OpenTimer);
        WINE_WOW_IMPL_CASE(PulseEvent);
        WINE_WOW_IMPL_CASE(QueryEvent);
        WINE_WOW_IMPL_CASE(QueryInformationJobObject);
        WINE_WOW_IMPL_CASE(QueryIoCompletion);
        WINE_WOW_IMPL_CASE(QueryMutant);
        WINE_WOW_IMPL_CASE(QueryObject);
        WINE_WOW_IMPL_CASE(QueryPerformanceCounter);
        WINE_WOW_IMPL_CASE(QuerySection);
        WINE_WOW_IMPL_CASE(QuerySemaphore);
        WINE_WOW_IMPL_CASE(QuerySymbolicLinkObject);
        WINE_WOW_IMPL_CASE(QueryTimer);
        WINE_WOW_IMPL_CASE(QueryTimerResolution);
        WINE_WOW_IMPL_CASE(RegisterThreadTerminatePort);
        WINE_WOW_IMPL_CASE(ReleaseKeyedEvent);
        WINE_WOW_IMPL_CASE(ReleaseMutant);
        WINE_WOW_IMPL_CASE(ReleaseSemaphore);
        WINE_WOW_IMPL_CASE(ReplyWaitReceivePort);
        WINE_WOW_IMPL_CASE(RequestWaitReplyPort);
        WINE_WOW_IMPL_CASE(ResetEvent);
        WINE_WOW_IMPL_CASE(SetEvent);
        WINE_WOW_IMPL_CASE(SetInformationDebugObject);
        WINE_WOW_IMPL_CASE(SetInformationJobObject);
        WINE_WOW_IMPL_CASE(SetInformationObject);
        WINE_WOW_IMPL_CASE(SetIoCompletion);
        WINE_WOW_IMPL_CASE(SecureConnectPort);
        WINE_WOW_IMPL_CASE(SetTimer);
        WINE_WOW_IMPL_CASE(SetTimerResolution);
        WINE_WOW_IMPL_CASE(SignalAndWaitForSingleObject);
        WINE_WOW_IMPL_CASE(TerminateJobObject);
        WINE_WOW_IMPL_CASE(TestAlert);
        WINE_WOW_IMPL_CASE(WaitForDebugEvent);
        WINE_WOW_IMPL_CASE(WaitForKeyedEvent);
        WINE_WOW_IMPL_CASE(WaitForMultipleObjects);
        WINE_WOW_IMPL_CASE(WaitForSingleObject);
        WINE_WOW_IMPL_CASE(YieldExecution);
        WINE_WOW_IMPL_CASE(AllocateReserveObject);
#if (NTDDI_VERSION >= 0x0A000000) /* in sysfuncs.h only for Win10 */
        WINE_WOW_IMPL_CASE(CompareObjects);
#endif
        WINE_WOW_IMPL_CASE(QueryDirectoryObject);
        WINE_WOW_IMPL_CASE(SetEventBoostPriority);
        WINE_WOW_IMPL_CASE(SetIoCompletionEx);

        /* wine/process.c */
        WINE_WOW_IMPL_CASE(AlertResumeThread);
        WINE_WOW_IMPL_CASE(AlertThread);
#if (NTDDI_VERSION >= NTDDI_WIN8) /* in sysfuncs.h only from Win8 */
        WINE_WOW_IMPL_CASE(AlertThreadByThreadId);
#endif
        WINE_WOW_IMPL_CASE(AssignProcessToJobObject);
#if (NTDDI_VERSION >= NTDDI_LONGHORN) /* in sysfuncs.h only from Vista */
        WINE_WOW_IMPL_CASE(CreateUserProcess);
#endif
        WINE_WOW_IMPL_CASE(DebugActiveProcess);
        WINE_WOW_IMPL_CASE(FlushWriteBuffer);
        WINE_WOW_IMPL_CASE(GetCurrentProcessorNumberEx);
        WINE_WOW_IMPL_CASE(GetNextProcess);
        WINE_WOW_IMPL_CASE(GetNextThread);
        WINE_WOW_IMPL_CASE(ImpersonateThread);
        WINE_WOW_IMPL_CASE(IsProcessInJob);
        WINE_WOW_IMPL_CASE(QueueApcThread);
        WINE_WOW_IMPL_CASE(RemoveProcessDebug);
        WINE_WOW_IMPL_CASE(ResumeProcess);
        WINE_WOW_IMPL_CASE(SetThreadExecutionState);
        WINE_WOW_IMPL_CASE(SuspendProcess);
#if (NTDDI_VERSION >= NTDDI_WIN8) /* in sysfuncs.h only from Win8 */
        WINE_WOW_IMPL_CASE(WaitForAlertByThreadId);
#endif
        
        /* syscall.c */
        WINE_WOW_IMPL_CASE(AddAtom);
        WINE_WOW_IMPL_CASE(AllocateLocallyUniqueId);
        WINE_WOW_IMPL_CASE(AllocateUuids);
        WINE_WOW_IMPL_CASE(CallbackReturn);
        WINE_WOW_IMPL_CASE(Close);
        WINE_WOW_IMPL_CASE(Continue);
        WINE_WOW_IMPL_CASE(DeleteAtom);
        WINE_WOW_IMPL_CASE(FindAtom);
        WINE_WOW_IMPL_CASE(GetCurrentProcessorNumber);
        WINE_WOW_IMPL_CASE(QueryDefaultLocale);
        WINE_WOW_IMPL_CASE(QueryDefaultUILanguage);
        WINE_WOW_IMPL_CASE(QueryInformationAtom);
        WINE_WOW_IMPL_CASE(QueryInstallUILanguage);
        WINE_WOW_IMPL_CASE(QueryLicenseValue);
        WINE_WOW_IMPL_CASE(RaiseException);
        WINE_WOW_IMPL_CASE(SetDebugFilterState);
        WINE_WOW_IMPL_CASE(SetDefaultLocale);
        WINE_WOW_IMPL_CASE(SetDefaultUILanguage);
        
        /* virtual.c */
        WINE_WOW_IMPL_CASE(AllocateVirtualMemory);
#if (NTDDI_VERSION >= 0x0A000000) /* in sysfuncs.h only for Win10 */
        WINE_WOW_IMPL_CASE(AllocateVirtualMemoryEx);
#endif
        WINE_WOW_IMPL_CASE(AreMappedFilesTheSame);
        WINE_WOW_IMPL_CASE(FlushInstructionCache);
        WINE_WOW_IMPL_CASE(FlushProcessWriteBuffers);
        WINE_WOW_IMPL_CASE(FlushVirtualMemory);
        WINE_WOW_IMPL_CASE(FreeVirtualMemory);
        WINE_WOW_IMPL_CASE(GetNlsSectionPtr);
        WINE_WOW_IMPL_CASE(GetWriteWatch);
        WINE_WOW_IMPL_CASE(InitializeNlsFiles);
        WINE_WOW_IMPL_CASE(LockVirtualMemory);
        WINE_WOW_IMPL_CASE(MapViewOfSection);
        WINE_WOW_IMPL_CASE(ProtectVirtualMemory);
        WINE_WOW_IMPL_CASE(QueryVirtualMemory);
        WINE_WOW_IMPL_CASE(Wow64AllocateVirtualMemory64);
        WINE_WOW_IMPL_CASE(Wow64ReadVirtualMemory64);
        WINE_WOW_IMPL_CASE(Wow64WriteVirtualMemory64);
        WINE_WOW_IMPL_CASE(Wow64GetNativeSystemInformation);
        WINE_WOW_IMPL_CASE(ReadVirtualMemory);
        WINE_WOW_IMPL_CASE(ResetWriteWatch);
#if (NTDDI_VERSION >= 0x0A000000) /* in sysfuncs.h only for Win10 */
        WINE_WOW_IMPL_CASE(SetInformationVirtualMemory);
#endif
        WINE_WOW_IMPL_CASE(UnlockVirtualMemory);
        WINE_WOW_IMPL_CASE(UnmapViewOfSection);
        WINE_WOW_IMPL_CASE(WriteVirtualMemory);
        
        /* wow64.c */
        WINE_WOW_IMPL_CASE(OpenProcess);
        WINE_WOW_IMPL_CASE(OpenThread);
        WINE_WOW_IMPL_CASE(CreateThread);
        WINE_WOW_IMPL_CASE(CreateProcess);
        WINE_WOW_IMPL_CASE(CreateProcessEx);
        WINE_WOW_IMPL_CASE(QueryInformationThread);
        WINE_WOW_IMPL_CASE(SetInformationThread);
        WINE_WOW_IMPL_CASE(QueryInformationProcess);
        WINE_WOW_IMPL_CASE(SetInformationProcess);
        WINE_WOW_IMPL_CASE(ResumeThread);
        WINE_WOW_IMPL_CASE(ApphelpCacheControl);
        WINE_WOW_IMPL_CASE(SuspendThread);
        WINE_WOW_IMPL_CASE(GetContextThread);
        WINE_WOW_IMPL_CASE(SetContextThread);

        /* thunks.c */
        WINE_WOW_IMPL_CASE(AcceptConnectPort);
        WINE_WOW_IMPL_CASE(ConnectPort);
        WINE_WOW_IMPL_CASE(CreateWaitablePort);
        WINE_WOW_IMPL_CASE(ListenPort);
        WINE_WOW_IMPL_CASE(ReplyPort);
        WINE_WOW_IMPL_CASE(ReplyWaitReplyPort);
        WINE_WOW_IMPL_CASE(ReplyWaitReceivePortEx);
        WINE_WOW_IMPL_CASE(RequestPort);
        WINE_WOW_IMPL_CASE(ImpersonateClientOfPort);
        WINE_WOW_IMPL_CASE(ReadRequestData);
        WINE_WOW_IMPL_CASE(WriteRequestData);
        WINE_WOW_IMPL_CASE(SetDefaultHardErrorPort);
        WINE_WOW_IMPL_CASE(AccessCheckByType);
        WINE_WOW_IMPL_CASE(AccessCheckByTypeResultList);
        WINE_WOW_IMPL_CASE(AccessCheckAndAuditAlarm);
        WINE_WOW_IMPL_CASE(OpenObjectAuditAlarm);
        WINE_WOW_IMPL_CASE(PrivilegeObjectAuditAlarm);
        WINE_WOW_IMPL_CASE(PrivilegedServiceAuditAlarm);
        WINE_WOW_IMPL_CASE(CloseObjectAuditAlarm);
        WINE_WOW_IMPL_CASE(DeleteObjectAuditAlarm);
        WINE_WOW_IMPL_CASE(QueryMultipleValueKey);
        WINE_WOW_IMPL_CASE(SaveKeyEx);
        WINE_WOW_IMPL_CASE(SaveMergedKeys);
        WINE_WOW_IMPL_CASE(UnloadKey2);
        WINE_WOW_IMPL_CASE(UnloadKeyEx);
        WINE_WOW_IMPL_CASE(QueryOpenSubKeys);
        WINE_WOW_IMPL_CASE(GetDevicePowerState);
        WINE_WOW_IMPL_CASE(IsSystemResumeAutomatic);
        WINE_WOW_IMPL_CASE(RequestWakeupLatency);
        WINE_WOW_IMPL_CASE(SetSystemPowerState);
        WINE_WOW_IMPL_CASE(ExtendSection);
        WINE_WOW_IMPL_CASE(SetSystemEnvironmentValue);
        WINE_WOW_IMPL_CASE(SetSystemEnvironmentValueEx);
        WINE_WOW_IMPL_CASE(QueryIntervalProfile);
        WINE_WOW_IMPL_CASE(SetUuidSeed);
#if (NTDDI_VERSION >= 0x06000000) /* in sysfuncs.h only from Vista */
        WINE_WOW_IMPL_CASE(CreatePrivateNamespace);
        WINE_WOW_IMPL_CASE(OpenPrivateNamespace);
        WINE_WOW_IMPL_CASE(DeletePrivateNamespace);
#endif

        case NumTerminateThread:
        {
            HANDLE hThread = get_handle(&pArgs);
            ULONG uCode = get_ulong(&pArgs);
            
            DPRINT1("Terminating thread %p with a WOW64 call from %p\n", hThread, NtCurrentProcess());
            
#ifdef _M_ARM64
            Fex.ThreadTerm(hThread ? hThread : NtCurrentThread(), uCode);
#else
            /* The thread ends here: free its CPU area, and what the 64-bit
             * loader gave it. The 32-bit one only knows its own part. */
            if (!hThread || hThread == NtCurrentThread())
            {
                PVOID Cpu = NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED];
                PVOID EntryContext;

                NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED] = NULL;
                if (Cpu)
                    RtlFreeHeap(RtlGetProcessHeap(), 0, Cpu);

                /* Still there when the 32-bit loader has not finished */
                EntryContext = NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO];
                NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO] = NULL;
                if (EntryContext)
                    RtlFreeHeap(RtlGetProcessHeap(), 0, EntryContext);
                LdrShutdownThread();
            }
#endif
            status = NtTerminateThread(hThread, uCode);
            break;
        }
        case NumTerminateProcess:
        {
            HANDLE hProcess = get_handle(&pArgs);
            ULONG uCode = get_ulong(&pArgs);
            
            DPRINT1("Terminating process %p with a WOW64 call from %p\n", hProcess, NtCurrentProcess());
            
#ifdef _M_ARM64
            Fex.ProcessTerm(hProcess, FALSE, 0);
#endif
            status = NtTerminateProcess(hProcess, uCode);
#ifdef _M_ARM64
            Fex.ProcessTerm(hProcess, TRUE, status);
#endif
            break;
        }
        case NumQueryDebugFilterState:
        {
            ULONG u1 = get_ulong(&pArgs);
            ULONG u2 = get_ulong(&pArgs);
            status = NtQueryDebugFilterState(u1, u2);
            break;
        }
        
        default:
        {
            if (syscallNum >= 0x1000)
            {
                return Wow64WinHandler(syscallNum - 0x1000, pArgs);
            }
            
            if (syscallNum < sizeof(mapping) / sizeof(*mapping))
            {
                DPRINT1("[Syscall %lX:%hs] ", syscallNum, mapping[syscallNum]);
            }
            else
            {
                DPRINT1("[Syscall %lX:???] ", syscallNum);
            }
            DPRINT1("WARNING: Unhandled 32-bit syscall 0x%lX(args at %p)\n", syscallNum, pArgs);
            status = STATUS_NOT_IMPLEMENTED;
        }
    }

    return status;
}

/*
 * The thunks read the 32-bit arguments and write the results back to the
 * caller's buffers from 64-bit code, and raise on values they can't
 * convert. A system call fails with the status of such an exception, as
 * the native system call fails with STATUS_ACCESS_VIOLATION for a bad
 * buffer, instead of the exception going unhandled in 64-bit code.
 */
NTSTATUS
WINAPI
Wow64SystemServiceEx(ULONG syscallNum,
                     UINT* pArgs)
{
    NTSTATUS status;

    _SEH2_TRY
    {
        status = Wow64DispatchSystemService(syscallNum, pArgs);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    Wow64FreeTempData();
    return status;
}

WINAPI
NTSTATUS
wow64_NtOpenProcess(UINT* pArgs)
{
    ULONG* pProcessHandle32 = get_ptr(&pArgs);
    ACCESS_MASK DesiredAcces = get_ulong(&pArgs);
    POBJECT_ATTRIBUTES32 pObjectAttributes32 = get_ptr(&pArgs);
    PCLIENT_ID32 pClientId32 = get_ptr(&pArgs);
    
    CLIENT_ID ClientId;
    struct object_attr64 ObjectAttributes;
    NTSTATUS Status;
    
    HANDLE ProcessHandle; 
    
    if (pProcessHandle32 == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Status = NtOpenProcess(&ProcessHandle,
                           DesiredAcces,
                           objattr_32to64(&ObjectAttributes, pObjectAttributes32),
                           client_id_32to64(&ClientId, pClientId32));

    if (NT_SUCCESS(Status))
    {
        *pProcessHandle32 = HandleToULong(ProcessHandle);
    }

    return Status;
}

WINAPI
NTSTATUS
wow64_NtOpenThread(UINT* pArgs)
{
    PULONG pThreadHandle32 = get_ptr(&pArgs);
    ACCESS_MASK DesiredAcces = get_ulong(&pArgs);
    POBJECT_ATTRIBUTES32 pObjectAttributes32 = get_ptr(&pArgs);
    PCLIENT_ID32 pClientId32 = get_ptr(&pArgs);
    
    CLIENT_ID ClientId;
    struct object_attr64 ObjectAttributes;
    NTSTATUS Status;
    
    HANDLE ThreadHandle; 
    
    if (pThreadHandle32 == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    
    Status = NtOpenThread(&ThreadHandle,
                          DesiredAcces,
                          objattr_32to64(&ObjectAttributes, pObjectAttributes32),
                          client_id_32to64(&ClientId, pClientId32));

    if (NT_SUCCESS(Status))
    {
        *pThreadHandle32 = HandleToULong(ThreadHandle);
    }
    
    return Status;
}

#ifndef _M_ARM64
NTSTATUS
WINAPI
wow64_NtContinue(UINT *pArgs)
{
    CONTEXT Context;

    PI386_CONTEXT pContext32 = get_ptr(&pArgs);
    BOOLEAN bRasieAlert = get_ulong(&pArgs);

    Wow64CopyContext32To64(&Context, pContext32);

    return NtContinue(&Context, bRasieAlert);
}

NTSTATUS
WINAPI
wow64_NtCreateThread(UINT* pArgs)
{
    PULONG phThread32 = get_ptr(&pArgs);
    ACCESS_MASK DesiredAccess = get_ulong(&pArgs);
    POBJECT_ATTRIBUTES32 pObjectAttributes32 = get_ptr(&pArgs);
    HANDLE hProcess = get_handle(&pArgs);
    PCLIENT_ID32 pClientId32 = get_ptr(&pArgs);
    PI386_CONTEXT pContext32 = get_ptr(&pArgs);
    PINITIAL_TEB32 pInitialTeb = get_ptr(&pArgs);
    BOOLEAN bCreateSuspended = get_ulong(&pArgs);

    CLIENT_ID ClientId;
    struct object_attr64 ObjAttr;
    INITIAL_TEB InitialTeb;
    CONTEXT Context;
    NTSTATUS Status;
    HANDLE hThread;

    InitialTeb.AllocatedStackBase = UlongToPtr(pInitialTeb->AllocatedStackBase);
    InitialTeb.PreviousStackBase = UlongToPtr(pInitialTeb->PreviousStackBase);
    InitialTeb.PreviousStackLimit = UlongToPtr(pInitialTeb->PreviousStackLimit);
    InitialTeb.StackBase = UlongToPtr(pInitialTeb->StackBase);
    InitialTeb.StackLimit = UlongToPtr(pInitialTeb->StackLimit);

    /* Convert the context to 64-bit */
    Wow64CopyContext32To64(&Context, pContext32);
    
    Context.SegSs = 0x2b;
    Context.SegEs = 0x2b;
    Context.SegDs = 0x2b;
    Context.SegFs = 0x53;
    Context.SegGs = 0x2b;
    Context.SegCs = 0x23;
    
    Status = Wow64TranslateEntrypoint32To64(hProcess, &Context, pContext32);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = NtCreateThread(&hThread,
                            DesiredAccess,
                            objattr_32to64(&ObjAttr,
                                           pObjectAttributes32),
                            hProcess,
                            &ClientId,
                            &Context,
                            &InitialTeb,
                            bCreateSuspended);

    pClientId32->UniqueProcess = HandleToUlong(ClientId.UniqueProcess);
    pClientId32->UniqueThread = HandleToUlong(ClientId.UniqueThread);
    *phThread32 = HandleToUlong(hThread);

    return Status;
}

#endif

NTSTATUS
NTAPI
wow64_NtCreateProcessEx(UINT *pArgs)
{
    HANDLE hProcessHandle;

    PULONG phProcessHandle32 = get_ptr(&pArgs);
    ACCESS_MASK DesiredAccess = get_ulong(&pArgs);
    POBJECT_ATTRIBUTES32 pObjectAttributes32 = get_ptr(&pArgs);
    HANDLE hParentProcess = get_handle(&pArgs);
    ULONG ulFlags = get_ulong(&pArgs);
    HANDLE hSectionHandle = get_handle(&pArgs);
    HANDLE hDebugPort = get_handle(&pArgs);
    HANDLE hExceptionPort = get_handle(&pArgs);
    BOOLEAN bInJob = get_ulong(&pArgs);

    struct object_attr64 attr;

    NTSTATUS Status;

    Status = NtCreateProcessEx(&hProcessHandle,
                               DesiredAccess,
                               objattr_32to64(&attr, pObjectAttributes32),
                               hParentProcess,
                               ulFlags,
                               hSectionHandle,
                               hDebugPort,
                               hExceptionPort,
                               bInJob);
    if (NT_SUCCESS(Status))
    {
        NtCurrentTeb32()->NtTib.ArbitraryUserPointer = 
            PtrToUlong(NtCurrentTeb()->NtTib.ArbitraryUserPointer);
        *phProcessHandle32 = HandleToUlong(hProcessHandle);
    }

    return Status;
}

NTSTATUS
NTAPI
wow64_NtCreateProcess(UINT *pArgs)
{
    HANDLE hProcessHandle;

    PULONG phProcessHandle32 = get_ptr(&pArgs);
    ACCESS_MASK DesiredAccess = get_ulong(&pArgs);
    POBJECT_ATTRIBUTES32 pObjectAttributes32 = get_ptr(&pArgs);
    HANDLE hParentProcess = get_handle(&pArgs);
    ULONG ulFlags = get_ulong(&pArgs);
    HANDLE hSectionHandle = get_handle(&pArgs);
    HANDLE hDebugPort = get_handle(&pArgs);
    HANDLE hExceptionPort = get_handle(&pArgs);

    struct object_attr64 attr;

    NTSTATUS Status;

    Status = NtCreateProcess(&hProcessHandle,
                             DesiredAccess,
                             objattr_32to64(&attr, pObjectAttributes32),
                             hParentProcess,
                             ulFlags,
                             hSectionHandle,
                             hDebugPort,
                             hExceptionPort);
    if (NT_SUCCESS(Status))
    {
        NtCurrentTeb32()->NtTib.ArbitraryUserPointer = 
            PtrToUlong(NtCurrentTeb()->NtTib.ArbitraryUserPointer);
        *phProcessHandle32 = HandleToUlong(hProcessHandle);
    }
  
    return Status;
}

NTSTATUS
NTAPI
wow64_NtResumeThread(UINT* pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    PULONG pSuspendCount = get_ptr(&pArgs);

    return NtResumeThread(hThread, pSuspendCount);
}

NTSTATUS
NTAPI
wow64_NtSuspendThread(UINT* pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    PULONG pSuspendCount = get_ptr(&pArgs);

    return NtSuspendThread(hThread, pSuspendCount);
}

#ifndef _M_ARM64
/*
 * A 32-bit caller gets the 32-bit context of a 32-bit thread: the one it runs
 * with, or while it is in a system call, the one it left (the kernel reads
 * that from the thread's CPU area), as on Windows.
 */
NTSTATUS
NTAPI
wow64_NtGetContextThread(UINT *pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    PI386_CONTEXT pContext32 = get_ptr(&pArgs);

    C_ASSERT(sizeof(I386_CONTEXT) == sizeof(WOW64_CONTEXT));
    return NtQueryInformationThread(hThread,
                                    ThreadWow64Context,
                                    pContext32,
                                    sizeof(*pContext32),
                                    NULL);
}

/*
 * The other way round: the kernel sets the registers of 32-bit code, or of a
 * thread in a system call, its CPU area, which KiWow64SystemCall32 loads when
 * the call returns.
 */
NTSTATUS
NTAPI
wow64_NtSetContextThread(UINT *pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    PI386_CONTEXT pContext32 = get_ptr(&pArgs);

    return NtSetInformationThread(hThread,
                                  ThreadWow64Context,
                                  pContext32,
                                  sizeof(*pContext32));
}

#endif

/**********************************************************************
 * NtSetInformationProcess
 *
 * @implemented
 */
NTSTATUS
NTAPI
wow64_NtSetInformationProcess(UINT* pArgs)
{
    HANDLE Handle = get_handle(&pArgs);
    PROCESSINFOCLASS Class = get_ulong(&pArgs);
    PVOID Information = get_ptr(&pArgs);
    ULONG Length = get_ulong(&pArgs);
    NTSTATUS Status;

    switch (Class)
    {
        /* Same layout in 32 and 64 bits */
        case ProcessIoCounters:  /* IO_COUNTERS */
        case ProcessTimes:  /* KERNEL_USER_TIMES */
        case ProcessBasePriority:  /* KPRIORITY */
        case ProcessRaisePriority:  /* ULONG */
        case ProcessDefaultHardErrorMode:  /* ULONG */
        case ProcessEnableAlignmentFaultFixup:  /* BOOLEAN */
        case ProcessPriorityClass:  /* PROCESS_PRIORITY_CLASS */
        case ProcessWx86Information:  /* ULONG */
        case ProcessHandleCount:  /* ULONG */
        case ProcessPriorityBoost:  /* ULONG */
        case ProcessSessionInformation:  /* PROCESS_SESSION_INFORMATION */
        case ProcessForegroundInformation:  /* PROCESS_FOREGROUND_BACKGROUND */
        case ProcessBreakOnTermination:  /* ULONG */
        case ProcessDebugFlags:  /* ULONG */
        case ProcessIoPriority:  /* IO_PRIORITY_HINT */
        case ProcessExecuteFlags:  /* ULONG */
        case ProcessCookie:  /* ULONG */
        case ProcessCycleTime:  /* PROCESS_CYCLE_TIME_INFORMATION */
        case ProcessPagePriority:  /* PAGE_PRIORITY_INFORMATION */
        case ProcessLdtInformation:  /* PROCESS_LDT_INFORMATION */
        case ProcessLdtSize:  /* PROCESS_LDT_SIZE */
        case ProcessIoPortHandlers:  /* kernel mode only */
        case ProcessWorkingSetWatch:  /* PROCESS_WS_WATCH_INFORMATION */
        case ProcessHandleTracing:  /* PROCESS_HANDLE_TRACING_ENABLE(_EX) */
        case ProcessMitigationPolicy:  /* PROCESS_MITIGATION_POLICY_INFORMATION */
        case ProcessPowerThrottlingState:  /* PROCESS_POWER_THROTTLING_STATE */
            return NtSetInformationProcess(Handle, Class, Information, Length);

        /*
         * Pointer-sized members: widen them. The 32-bit buffer is checked
         * the way the native call checks the native one, its length first,
         * then its alignment; a bad address faults when read, and the fault
         * becomes the status (see Wow64SystemServiceEx).
         */
        case ProcessAffinityMask:  /* KAFFINITY */
        {
            KAFFINITY Affinity;

            Status = Wow64CheckBuffer(Information, Length, sizeof(ULONG), sizeof(ULONG));
            if (!NT_SUCCESS(Status))
                return Status;
            Affinity = *(PULONG)Information;
            return NtSetInformationProcess(Handle, Class, &Affinity, sizeof(Affinity));
        }

        case ProcessExceptionPort:  /* HANDLE */
        case ProcessDeviceMap:  /* PROCESS_DEVICEMAP_INFORMATION.Set: HANDLE */
        {
            HANDLE Value;

            Status = Wow64CheckBuffer(Information, Length, sizeof(ULONG), sizeof(ULONG));
            if (!NT_SUCCESS(Status))
                return Status;
            Value = LongToHandle(*(PULONG)Information);
            return NtSetInformationProcess(Handle, Class, &Value, sizeof(Value));
        }

        case ProcessAccessToken:  /* PROCESS_ACCESS_TOKEN */
        {
            PROCESS_ACCESS_TOKEN Token;

            Status = Wow64CheckBuffer(Information, Length, 2 * sizeof(ULONG), sizeof(ULONG));
            if (!NT_SUCCESS(Status))
                return Status;
            Token.Token = LongToHandle(((PULONG)Information)[0]);
            Token.Thread = LongToHandle(((PULONG)Information)[1]);
            return NtSetInformationProcess(Handle, Class, &Token, sizeof(Token));
        }

        case ProcessQuotaLimits:  /* QUOTA_LIMITS */
        {
            QUOTA_LIMITS32 *Limits32 = Information;
            QUOTA_LIMITS Limits;

            Status = Wow64CheckBuffer(Information, Length, sizeof(*Limits32), sizeof(ULONG));
            if (!NT_SUCCESS(Status))
                return Status;
            RtlZeroMemory(&Limits, sizeof(Limits));
            Limits.PagedPoolLimit = Limits32->PagedPoolLimit;
            Limits.NonPagedPoolLimit = Limits32->NonPagedPoolLimit;
            Limits.MinimumWorkingSetSize = Limits32->MinimumWorkingSetSize;
            Limits.MaximumWorkingSetSize = Limits32->MaximumWorkingSetSize;
            Limits.PagefileLimit = Limits32->PagefileLimit;
            Limits.TimeLimit = Limits32->TimeLimit;
            return NtSetInformationProcess(Handle, Class, &Limits, sizeof(Limits));
        }

        case ProcessThreadStackAllocation:  /* PROCESS_STACK_ALLOCATION_INFORMATION(_EX) */
        {
            PROCESS_STACK_ALLOCATION_INFORMATION32 *Stack32;
            struct
            {
                ULONG PreferredNode;
                ULONG Reserved[3];
                SIZE_T ReserveSize;
                SIZE_T ZeroBits;
                PVOID StackBase;
            } Stack;

            RtlZeroMemory(&Stack, sizeof(Stack));
            if (Length == sizeof(PROCESS_STACK_ALLOCATION_INFORMATION32))
            {
                Stack32 = Information;
            }
            else if (Length == sizeof(PROCESS_STACK_ALLOCATION_INFORMATION_EX32))
            {
                PROCESS_STACK_ALLOCATION_INFORMATION_EX32 *StackEx32 = Information;

                Stack.PreferredNode = StackEx32->PreferredNode;
                Stack.Reserved[0] = StackEx32->Reserved0;
                Stack.Reserved[1] = StackEx32->Reserved1;
                Stack.Reserved[2] = StackEx32->Reserved2;
                Stack32 = &StackEx32->AllocInfo;
            }
            else
            {
                return STATUS_INFO_LENGTH_MISMATCH;
            }

            Stack.ReserveSize = Stack32->ReserveSize;
            Stack.ZeroBits = get_zero_bits(Stack32->ZeroBits);
            Status = NtSetInformationProcess(Handle, Class, &Stack, sizeof(Stack));
            if (NT_SUCCESS(Status))
                Stack32->StackBase = PtrToUlong(Stack.StackBase);
            return Status;
        }

        default:
            DPRINT1("WOW64: NtSetInformationProcess class %lu is not thunked\n", Class);
            return STATUS_INVALID_INFO_CLASS;
    }
}


/**********************************************************************
 * wow64_NtApphelpCacheControl
 *
 * @implemented
 */
NTSTATUS
NTAPI
wow64_NtApphelpCacheControl(UINT* pArgs)
{
    APPHELP_CACHE_SERVICE_LOOKUP ServiceData;
    
    APPHELPCACHESERVICECLASS Service = get_ulong(&pArgs);
    PAPPHELP_CACHE_SERVICE_LOOKUP32 ServiceData32 = get_ptr(&pArgs);
    
    ServiceData.ImageHandle = LongToHandle(ServiceData32->ImageHandle);
    unicode_str_32to64(&ServiceData.ImageName, &ServiceData32->ImageName);
    
    return NtApphelpCacheControl(Service, &ServiceData);
}

typedef struct _THREAD_DESCRIPTOR_INFORMATION32
{
    ULONG Selector;
    ULONG Descriptor[2]; /* LDT_ENTRY */
} THREAD_DESCRIPTOR_INFORMATION32, *PTHREAD_DESCRIPTOR_INFORMATION32;

/* The address of the 32-bit TEB, which follows the native one, or 0 if the
   thread belongs to a 64-bit process */
static
ULONG
Wow64GetTeb32(PTHREAD_BASIC_INFORMATION BasicInfo)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    CLIENT_ID ClientId;
    HANDLE Process;
    BOOL IsWow64;

    if (BasicInfo->TebBaseAddress == NULL)
        return 0;

    if (BasicInfo->ClientId.UniqueProcess != NtCurrentTeb()->ClientId.UniqueProcess)
    {
        ClientId.UniqueProcess = BasicInfo->ClientId.UniqueProcess;
        ClientId.UniqueThread = NULL;
        InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
        if (!NT_SUCCESS(NtOpenProcess(&Process,
                                      PROCESS_QUERY_LIMITED_INFORMATION,
                                      &ObjectAttributes,
                                      &ClientId)))
        {
            return 0;
        }
        IsWow64 = is_process_wow64(Process);
        NtClose(Process);
        if (!IsWow64)
            return 0;
    }

    return (ULONG)ROUND_TO_PAGES((ULONG_PTR)((PTEB)BasicInfo->TebBaseAddress + 1));
}

NTSTATUS
NTAPI
wow64_NtQueryInformationThread(UINT* pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    THREADINFOCLASS InfoClass = get_ulong(&pArgs);
    PVOID pThreadInfo32 = get_ptr(&pArgs);
    ULONG uInfoLength32 = get_ulong(&pArgs);
    PULONG pRetLen32 = get_ptr(&pArgs);

    ULONG RetLen = 0;
    NTSTATUS Status;

    switch (InfoClass)
    {
        case ThreadBasicInformation:
        {
            THREAD_BASIC_INFORMATION BasicInfo;
            PTHREAD_BASIC_INFORMATION32 pBasicInfo32 = pThreadInfo32;

            /* A fixed-size class takes exactly its 32-bit size and a ULONG-aligned
               buffer, checked in that order as natively */
            if (uInfoLength32 != sizeof(*pBasicInfo32))
                return STATUS_INFO_LENGTH_MISMATCH;
            if ((ULONG_PTR)pThreadInfo32 & (sizeof(ULONG) - 1))
                return STATUS_DATATYPE_MISALIGNMENT;

            Status = NtQueryInformationThread(hThread,
                                              InfoClass,
                                              &BasicInfo,
                                              sizeof(BasicInfo),
                                              &RetLen);
            if (!NT_SUCCESS(Status))
                return Status;

            pBasicInfo32->AffinityMask = (ULONG)BasicInfo.AffinityMask;
            pBasicInfo32->BasePriority = BasicInfo.BasePriority;
            pBasicInfo32->ClientId.UniqueProcess =
                HandleToUlong(BasicInfo.ClientId.UniqueProcess);
            pBasicInfo32->ClientId.UniqueThread =
                HandleToUlong(BasicInfo.ClientId.UniqueThread);
            pBasicInfo32->ExitStatus = BasicInfo.ExitStatus;
            pBasicInfo32->Priority = BasicInfo.Priority;
            pBasicInfo32->TebBaseAddress = Wow64GetTeb32(&BasicInfo);

            if (pRetLen32 != NULL)
                *pRetLen32 = sizeof(*pBasicInfo32);
            return Status;
        }

        /* Classes whose data has the same layout for 32 and 64-bit callers */
        case ThreadTimes:                   /* KERNEL_USER_TIMES */
        case ThreadPerformanceCount:        /* LARGE_INTEGER */
        case ThreadAmILastThread:           /* ULONG */
        case ThreadIsIoPending:             /* ULONG */
        case ThreadPriorityBoost:           /* ULONG */
        case ThreadHideFromDebugger:        /* BOOLEAN */
        case ThreadBreakOnTermination:      /* ULONG */
        case ThreadIsTerminated:            /* ULONG */
        case ThreadIoPriority:              /* IO_PRIORITY_HINT */
        case ThreadPagePriority:            /* ULONG */
        case ThreadActualBasePriority:      /* LONG */
        case ThreadSuspendCount:            /* ULONG */
        case ThreadIdealProcessorEx:        /* PROCESSOR_NUMBER */
        case ThreadCycleTime:               /* THREAD_CYCLE_TIME_INFORMATION */
        case ThreadHeterogeneousCpuPolicy:  /* KHETERO_CPU_POLICY */
        case ThreadDynamicCodePolicyInfo:   /* ULONG */
        case ThreadExplicitCaseSensitivity: /* ULONG */
        case ThreadSubsystemInformation:    /* SUBSYSTEM_INFORMATION_TYPE */
            return NtQueryInformationThread(hThread,
                                            InfoClass,
                                            pThreadInfo32,
                                            uInfoLength32,
                                            pRetLen32);

        /* THREAD_DESCRIPTOR_INFORMATION: the selectors of 32-bit code */
        case ThreadDescriptorTableEntry:
        {
            PTHREAD_DESCRIPTOR_INFORMATION32 pDescriptor = pThreadInfo32;
            THREAD_BASIC_INFORMATION BasicInfo;
            ULONG Base = 0, Limit = 0, Flags = 0;

            if (uInfoLength32 != sizeof(*pDescriptor))
                return STATUS_INFO_LENGTH_MISMATCH;

            Status = NtQueryInformationThread(hThread,
                                              ThreadBasicInformation,
                                              &BasicInfo,
                                              sizeof(BasicInfo),
                                              NULL);
            if (!NT_SUCCESS(Status))
                return Status;

            switch (pDescriptor->Selector & ~3)
            {
                case 0:
                    break;

                case 0x20: /* 32-bit code, 4 GB */
                    Limit = 0xFFFFF;
                    Flags = 0x00C0FB00;
                    break;

                case 0x28: /* 32-bit data, 4 GB */
                    Limit = 0xFFFFF;
                    Flags = 0x00C0F300;
                    break;

                case 0x50: /* 32-bit data, the TEB */
                    Base = Wow64GetTeb32(&BasicInfo);
                    Limit = 0xFFF;
                    Flags = 0x0040F300;
                    break;

                default:
                    return STATUS_UNSUCCESSFUL;
            }

            pDescriptor->Descriptor[0] = (Limit & 0xFFFF) | (Base << 16);
            pDescriptor->Descriptor[1] = ((Base >> 16) & 0xFF) | Flags |
                                         (Limit & 0xF0000) | (Base & 0xFF000000);
            if (pRetLen32 != NULL)
                *pRetLen32 = sizeof(pDescriptor->Descriptor);
            return STATUS_SUCCESS;
        }

        /* A pointer-sized value */
        case ThreadQuerySetWin32StartAddress:
        {
            ULONG_PTR Data;

            if (uInfoLength32 != sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if ((ULONG_PTR)pThreadInfo32 & (sizeof(ULONG) - 1))
                return STATUS_DATATYPE_MISALIGNMENT;

            Status = NtQueryInformationThread(hThread, InfoClass, &Data, sizeof(Data), NULL);
            if (!NT_SUCCESS(Status))
                return Status;

            *(PULONG)pThreadInfo32 = (ULONG)Data;
            if (pRetLen32 != NULL)
                *pRetLen32 = sizeof(ULONG);
            return Status;
        }

        /* GROUP_AFFINITY with a 32-bit KAFFINITY */
        case ThreadGroupInformation:
        case ThreadActualGroupAffinity:
        {
            GROUP_AFFINITY Affinity;
            GROUP_AFFINITY32 *pAffinity32 = pThreadInfo32;

            if (uInfoLength32 != sizeof(*pAffinity32))
                return STATUS_INFO_LENGTH_MISMATCH;
            if ((ULONG_PTR)pThreadInfo32 & (sizeof(ULONG) - 1))
                return STATUS_DATATYPE_MISALIGNMENT;

            Status = NtQueryInformationThread(hThread, InfoClass, &Affinity, sizeof(Affinity), NULL);
            if (!NT_SUCCESS(Status))
                return Status;

            RtlZeroMemory(pAffinity32, sizeof(*pAffinity32));
            pAffinity32->Mask = (ULONG)Affinity.Mask;
            pAffinity32->Group = Affinity.Group;
            if (pRetLen32 != NULL)
                *pRetLen32 = sizeof(*pAffinity32);
            return Status;
        }

        /* THREAD_NAME_INFORMATION: a UNICODE_STRING followed by its text */
        case ThreadNameInformation:
        {
            PTHREAD_NAME_INFORMATION pName;
            THREAD_NAME_INFORMATION32 *pName32 = pThreadInfo32;
            ULONG Size;

            if (uInfoLength32 >= sizeof(*pName32))
            {
                Size = sizeof(*pName) + uInfoLength32 - sizeof(*pName32);
                pName = Wow64AllocateTemp(Size);
                if (pName == NULL)
                    return STATUS_NO_MEMORY;

                Status = NtQueryInformationThread(hThread, InfoClass, pName, Size, &RetLen);
                if (NT_SUCCESS(Status))
                {
                    pName32->ThreadName.Length = pName->ThreadName.Length;
                    pName32->ThreadName.MaximumLength = pName->ThreadName.MaximumLength;
                    pName32->ThreadName.Buffer = PtrToUlong(pName32 + 1);
                    RtlCopyMemory(pName32 + 1, pName + 1, pName->ThreadName.MaximumLength);
                }
            }
            else
            {
                Status = NtQueryInformationThread(hThread, InfoClass, NULL, 0, &RetLen);
            }

            if (pRetLen32 != NULL &&
                (NT_SUCCESS(Status) || Status == STATUS_BUFFER_TOO_SMALL))
            {
                *pRetLen32 = RetLen - sizeof(*pName) + sizeof(*pName32);
            }
            return Status;
        }

        default:
            break;
    }

    DPRINT1("Invalid class %X given to %s, investigate.\n", InfoClass, __func__);
    return STATUS_INVALID_INFO_CLASS;
}

NTSTATUS
NTAPI
wow64_NtSetInformationThread(UINT* pArgs)
{
    HANDLE hThread = get_handle(&pArgs);
    THREADINFOCLASS InfoClass = get_ulong(&pArgs);
    PVOID pThreadInfo32 = get_ptr(&pArgs);
    ULONG uInfoLength32 = get_ulong(&pArgs);

    switch (InfoClass)
    {
        /*
         * Classes whose data is a single pointer-sized value: the 32-bit client
         * passes a 4-byte value but the 64-bit kernel expects a ULONG_PTR/HANDLE,
         * so widen it through a native-sized local.
         */
        case ThreadAffinityMask:
        case ThreadImpersonationToken:
        case ThreadQuerySetWin32StartAddress:
        {
            ULONG_PTR NativeValue;

            if (uInfoLength32 < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;

            NativeValue = *(PULONG)pThreadInfo32;
            return NtSetInformationThread(hThread,
                                          InfoClass,
                                          &NativeValue,
                                          sizeof(NativeValue));
        }

        /* GROUP_AFFINITY with a 32-bit KAFFINITY */
        case ThreadGroupInformation:
        {
            GROUP_AFFINITY32 *pAffinity32 = pThreadInfo32;
            GROUP_AFFINITY Affinity;

            if (uInfoLength32 != sizeof(*pAffinity32))
                return STATUS_INFO_LENGTH_MISMATCH;

            Affinity.Mask = pAffinity32->Mask;
            Affinity.Group = pAffinity32->Group;
            RtlCopyMemory(Affinity.Reserved, pAffinity32->Reserved, sizeof(Affinity.Reserved));
            return NtSetInformationThread(hThread,
                                          InfoClass,
                                          &Affinity,
                                          sizeof(Affinity));
        }

        /* THREAD_NAME_INFORMATION, a UNICODE_STRING */
        case ThreadNameInformation:
        {
            PUNICODE_STRING32 pName32 = pThreadInfo32;
            UNICODE_STRING Name;

            if (uInfoLength32 != sizeof(*pName32))
                return STATUS_INFO_LENGTH_MISMATCH;

            Name.Length = pName32->Length;
            Name.MaximumLength = pName32->MaximumLength;
            Name.Buffer = UlongToPtr(pName32->Buffer);
            return NtSetInformationThread(hThread,
                                          InfoClass,
                                          &Name,
                                          sizeof(Name));
        }

        /*
         * Remaining set classes take a LONG/ULONG/BOOLEAN scalar or no buffer at
         * all (e.g. ThreadHideFromDebugger), all of which are binary-compatible
         * between the 32-bit and 64-bit views, so forward them as-is.
         */
        default:
            return NtSetInformationThread(hThread,
                                          InfoClass,
                                          pThreadInfo32,
                                          uInfoLength32);
    }
}

/*
 * The 32-bit state the thread's current system call left, see srasm.S.
 * On ARM64 the CPU area belongs to the FEX emulator.
 */
static
VOID
Wow64SaveCpuContext(PI386_CONTEXT Context)
{
#ifndef _M_ARM64
    PWOW64_CPU_AREA Cpu = NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED];

    if (Cpu)
        RtlCopyMemory(Context, &Cpu->Context, sizeof(*Context));
#endif
}

static
VOID
Wow64RestoreCpuContext(const I386_CONTEXT *Context)
{
#ifndef _M_ARM64
    PWOW64_CPU_AREA Cpu = NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED];

    if (Cpu)
        RtlCopyMemory(&Cpu->Context, Context, sizeof(*Context));
#endif
}

BOOL
WINAPI
DllMain(HANDLE hDll,
        DWORD dwReason,
        LPVOID lpReserved)
{
    return TRUE;
}

#ifndef _M_ARM64
static
PULONG
GetKernelCallbackTable32()
{
    return UlongToPtr(NtCurrentPeb32()->KernelCallbackTable);
}

NTSTATUS 
WINAPI 
Wow64KiUserCallbackDispatcher(ULONG nCallback, 
                              PVOID IN pArgs, 
                              ULONG nArgLen, 
                              PVOID* OUT ppReturn, 
                              PULONG OUT pnRetLen)
{    
    USER_CALLBACK_FRAME frame;
    ULONG Args64[2];
    I386_CONTEXT Saved32;
    PWOW64_CPU_AREA Cpu = NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED];
    ULONG64 ReturnFrame = Cpu ? Cpu->ReturnFrame : 0;
    
    /* The callback's own system calls overwrite the 32-bit state this
       thread's system call left; it is still in that call afterwards */
    Wow64SaveCpuContext(&Saved32);

    Args64[0] = PtrToUlong(pArgs);
    Args64[1] = nArgLen;
    
    frame.prev_frame = NtCurrentTeb()->TlsSlots[WOW64_TLS_USERCALLBACKDATA];
    frame.temp_list  = NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST];
    frame.ret_ptr    = ppReturn;
    frame.ret_len    = pnRetLen;

    /* What a callback leaves that returns without NtCallbackReturn */
    *ppReturn = NULL;
    *pnRetLen = 0;

    NtCurrentTeb()->TlsSlots[WOW64_TLS_USERCALLBACKDATA] = &frame;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST] = NULL;
    
    if (!setjmp(frame.jmpbuf))
    {
        /*
         * The user-mode callback returns by longjmp()ing back here from
         * wow64_NtCallbackReturn().  On amd64 the CRT longjmp() performs a full
         * SEH stack unwind (RtlUnwind) whenever the jump buffer carries a frame
         * pointer.  The stack between the longjmp() site and this setjmp()
         * crosses the hand-written 32<->64 transition trampolines (the
         * "heaven's gate" and Wow64CallFunction32 in srasm.S), which carry no
         * unwind information, so that unwind walks off into garbage and wedges
         * the thread (observed when a window-proc callback creates a second GUI
         * thread, e.g. Task Manager's page-refresh worker).  A callback return
         * is a context restore, not a C++/SEH unwind, so clear the saved frame
         * pointer to force longjmp() down its non-unwinding register-restore
         * path (__longjmp_noframe) -- matching the Wine wow64 layer, which uses
         * __wine_setjmpex with a NULL frame for exactly this reason.
         */
        ((_JUMP_BUFFER *)(void *)frame.jmpbuf)->Frame = 0;
        NtCurrentTeb32()->LastErrorValue = NtCurrentTeb()->LastErrorValue;
        /* Most callbacks leave with NtCallbackReturn, but some just return */
        frame.status = Wow64CallFunction32(GetKernelCallbackTable32()[nCallback], Args64, 2);
    }
   
    /* The callback can have changed it, see Wow64WinHandler */
    NtCurrentTeb()->LastErrorValue = NtCurrentTeb32()->LastErrorValue;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_USERCALLBACKDATA] = frame.prev_frame;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST] = frame.temp_list;
    /* NtCallbackReturn does not come back through Wow64CallFunction32 */
    if (Cpu)
        Cpu->ReturnFrame = ReturnFrame;
    Wow64RestoreCpuContext(&Saved32);
    return frame.status;
}

/*
 * Run a 32-bit APC routine. The thread is in an alertable wait inside a
 * system call, whose temporary thunk data must survive the system calls the
 * routine makes in turn.
 */
static
VOID
Wow64CallApc32(ULONG Routine, ULONG Arg1, ULONG Arg2, ULONG Arg3)
{
    PVOID TempList = NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST];
    ULONG Args[3];
    I386_CONTEXT Saved32;

    Wow64SaveCpuContext(&Saved32);
    Args[0] = Arg1;
    Args[1] = Arg2;
    Args[2] = Arg3;

    NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST] = NULL;
    Wow64CallFunction32(Routine, Args, 3);
    Wow64FreeTempData();
    NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST] = TempList;
    Wow64RestoreCpuContext(&Saved32);
}

/* The native routine of a plain 32-bit APC, see apc_32to64() */
VOID
NTAPI
Wow64ApcRoutine(ULONG_PTR Arg1, ULONG_PTR Arg2, ULONG_PTR Arg3)
{
    Wow64CallApc32((ULONG)(Arg1 >> 32), (ULONG)Arg1, (ULONG)Arg2, (ULONG)Arg3);
}

/* The native routine of a 32-bit I/O APC, see io_apc_32to64() */
VOID
NTAPI
Wow64IoApcRoutine(PVOID Context, PIO_STATUS_BLOCK IoStatusBlock, ULONG Reserved)
{
    PWOW64_IO_APC Apc = Context;
    WOW64_IO_APC Copy = *Apc;

    UNREFERENCED_PARAMETER(IoStatusBlock);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Apc);
    Wow64CallApc32(Copy.Routine, Copy.Context, Copy.IoStatusBlock, Reserved);
}
#endif

/*
 * The 32-bit ntdll's system call stubs (mov eax, <number>) must use the
 * numbering Wow64SystemServiceEx() dispatches by: both come from
 * ntoskrnl/include/sysfuncs.h, whose NTDDI-gated entries shift every later
 * number, so a guest built for another REACTOS_TARGET_NT than this host sends
 * each call to a different service (NtQueryVirtualMemory to NtQueryValueKey).
 * Check stubs at both ends of the table, past the gated entries and the WoW64
 * services after it; a mismatch is a broken build, not something a process
 * can run with.
 */
static
NTSTATUS
Wow64CheckSystemCallNumbers(PVOID NtDll32Base)
{
    static const struct
    {
        ANSI_STRING Name;
        ULONG Number;
    } Stubs[] =
    {
        { RTL_CONSTANT_STRING("NtAcceptConnectPort"), NumAcceptConnectPort },
        { RTL_CONSTANT_STRING("NtQueryVirtualMemory"), NumQueryVirtualMemory },
        { RTL_CONSTANT_STRING("NtYieldExecution"), NumYieldExecution },
        /* Appended by ntoskrnl/ntdll.S after the whole table */
        { RTL_CONSTANT_STRING("NtWow64ReadVirtualMemory64"), NumWow64ReadVirtualMemory64 },
        { RTL_CONSTANT_STRING("NtWow64GetNativeSystemInformation"), NumWow64GetNativeSystemInformation },
    };
    NTSTATUS Status;
    PUCHAR Code;
    ULONG Number, i;

    for (i = 0; i < _countof(Stubs); i++)
    {
#ifdef _M_ARM64
        Code = RtlFindExportedRoutineByName(NtDll32Base, Stubs[i].Name.Buffer);
        Status = Code ? STATUS_SUCCESS : STATUS_ENTRYPOINT_NOT_FOUND;
#else
        Status = Wow64FindDllExport(NtDll32Base, Stubs[i].Name.Buffer, (PVOID*)&Code);
#endif
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("WOW64: 32-bit ntdll.dll has no %Z: 0x%08lx\n", &Stubs[i].Name, Status);
            return Status;
        }

        /* mov eax, imm32 */
        Number = (Code[0] == 0xB8) ? *(ULONG UNALIGNED *)&Code[1] : MAXULONG;
        if (Number != Stubs[i].Number)
        {
            DPRINT1("WOW64: 32-bit ntdll.dll issues %Z as system call 0x%lx, this host dispatches 0x%lx: "
                    "the WoW64 guest was built for another REACTOS_TARGET_NT\n",
                    &Stubs[i].Name, Number, Stubs[i].Number);
            ASSERT(Number == Stubs[i].Number);
            return STATUS_INVALID_IMAGE_FORMAT;
        }
    }

    return STATUS_SUCCESS;
}

#ifndef _M_ARM64
static
VOID
Wow64InitSysWow64Paths(VOID)
{
    UNICODE_STRING UnexpandedSysRoot = RTL_CONSTANT_STRING(L"%SystemRoot%");
    UNICODE_STRING SystemRootString;
    WCHAR Buffer[MAX_PATH] = { 0 };

    RtlInitEmptyUnicodeString(&SystemRootString, Buffer, sizeof(Buffer));
    RtlExpandEnvironmentStrings_U(NULL, &UnexpandedSysRoot, &SystemRootString, NULL);

    _snwprintf(NtDll32Path, MAX_PATH, L"%ls\\SysWOW64\\ntdll.dll", Buffer);

    _snwprintf(Kernel32Path, MAX_PATH, L"%ls\\SysWOW64\\kernel32.dll", Buffer);
    RtlInitUnicodeString(&Kernel32Str, Kernel32Path);
}

/* Fix up a 32-bit image that is not at its preferred address */
static
NTSTATUS
Wow64RelocateImage32(PVOID Base, PIMAGE_NT_HEADERS32 NtHeaders)
{
    LONG_PTR Delta = (LONG_PTR)Base - NtHeaders->OptionalHeader.ImageBase;
    PIMAGE_SECTION_HEADER Section = IMAGE_FIRST_SECTION(NtHeaders);
    PIMAGE_BASE_RELOCATION Block, End;
    ULONG Protect[96], Size, i;
    NTSTATUS Status;

    Block = RtlImageDirectoryEntryToData(Base, TRUE, IMAGE_DIRECTORY_ENTRY_BASERELOC, &Size);
    if (Block == NULL || NtHeaders->FileHeader.NumberOfSections > _countof(Protect))
        return STATUS_CONFLICTING_ADDRESSES;

    for (i = 0; i < NtHeaders->FileHeader.NumberOfSections; i++)
    {
        PVOID Address = (PUCHAR)Base + Section[i].VirtualAddress;
        SIZE_T Length = max(Section[i].Misc.VirtualSize, Section[i].SizeOfRawData);

        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Address, &Length,
                                        PAGE_READWRITE, &Protect[i]);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    End = (PIMAGE_BASE_RELOCATION)((PUCHAR)Block + Size);
    while (Block < End && Block->SizeOfBlock > sizeof(*Block))
    {
        Block = LdrProcessRelocationBlock((ULONG_PTR)Base + Block->VirtualAddress,
                                          (Block->SizeOfBlock - sizeof(*Block)) / sizeof(USHORT),
                                          (PUSHORT)(Block + 1),
                                          Delta);
        if (Block == NULL)
            return STATUS_INVALID_IMAGE_FORMAT;
    }

    for (i = 0; i < NtHeaders->FileHeader.NumberOfSections; i++)
    {
        PVOID Address = (PUCHAR)Base + Section[i].VirtualAddress;
        SIZE_T Length = max(Section[i].Misc.VirtualSize, Section[i].SizeOfRawData);
        ULONG OldProtect;

        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Address, &Length,
                                        Protect[i], &OldProtect);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    return NtFlushInstructionCache(NtCurrentProcess(), NULL, 0);
}

/*
 * Map the 32-bit ntdll. The 64-bit loader must not know it: its module list
 * would name two modules "ntdll.dll", and a search by name could give either.
 */
static
NTSTATUS
Wow64MapNtDll32(VOID)
{
    PTEB Teb = NtCurrentTeb();
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING NtPath;
    HANDLE FileHandle, SectionHandle;
    PVOID UserPointer;
    SIZE_T ViewSize = 0;
    NTSTATUS Status;

    if (!RtlDosPathNameToNtPathName_U(NtDll32Path, &NtPath, NULL, NULL))
        return STATUS_OBJECT_PATH_SYNTAX_BAD;

    InitializeObjectAttributes(&ObjectAttributes, &NtPath, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&FileHandle,
                        SYNCHRONIZE | FILE_EXECUTE | FILE_READ_DATA,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_DELETE,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    RtlFreeUnicodeString(&NtPath);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtCreateSection(&SectionHandle,
                             SECTION_MAP_READ | SECTION_MAP_EXECUTE |
                                 SECTION_MAP_WRITE | SECTION_QUERY,
                             NULL,
                             NULL,
                             PAGE_EXECUTE,
                             SEC_IMAGE,
                             FileHandle);
    NtClose(FileHandle);
    if (!NT_SUCCESS(Status))
        return Status;

    /* A debugger finds the name of the image here, as for any other DLL */
    UserPointer = Teb->NtTib.ArbitraryUserPointer;
    Teb->NtTib.ArbitraryUserPointer = NtDll32Path;
    Status = NtMapViewOfSection(SectionHandle,
                                NtCurrentProcess(),
                                &NtDll32,
                                get_zero_bits(0),
                                0,
                                NULL,
                                &ViewSize,
                                ViewShare,
                                0,
                                PAGE_READWRITE);
    Teb->NtTib.ArbitraryUserPointer = UserPointer;
    NtClose(SectionHandle);

    if (Status == STATUS_IMAGE_NOT_AT_BASE)
        Status = Wow64RelocateImage32(NtDll32, (PIMAGE_NT_HEADERS32)RtlImageNtHeader(NtDll32));
    return Status;
}

#endif

static
NTSTATUS
Wow64InitProcess(PCONTEXT pContext)
{
    NTSTATUS Status;
    PPEB32 WowPeb = NULL;
    PRTL_USER_PROCESS_PARAMETERS32 ProcParams32 = NULL;
    PPEB Peb = NtCurrentPeb();
    IMAGE_NT_HEADERS32 *NtHeaders = NULL;

#ifdef _M_ARM64
    NtDll32 = Wow64FexGuestNtdll();
    if (!NtDll32)
        return STATUS_DLL_NOT_FOUND;
#else
    Wow64InitSysWow64Paths();

    Status = Wow64InitEntrypointTranslation();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WOW64: entrypoint translation initialization failed: 0x%08lx\n", Status);
        return Status;
    }

    NtHeaders = (IMAGE_NT_HEADERS32 *)RtlImageNtHeader(Peb->ImageBaseAddress);

    /* As on Windows, an image that is not large address aware gets the low
       2 GB only. ZeroBits above 32 is an address mask (see get_zero_bits). */
    if (NtHeaders && (NtHeaders->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE))
        highest_user_address = 0xFFFEFFFF;
    else
        highest_user_address = 0x7FFEFFFF;
    default_zero_bits = highest_user_address | 0x7FFFFFFF;

    Status = Wow64MapNtDll32();
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WOW64: 32-bit ntdll.dll could not be loaded: 0x%08lx\n", Status);
        return Status;
    }

#endif
    Status = Wow64CheckSystemCallNumbers(NtDll32);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessWow64Information,
                                       &WowPeb,
                                       sizeof(WowPeb),
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("Getting PEB32 info failed: %lx\n", Status);
        return Status;
    }
    
    ProcParams32 = build_wow64_parameters(Peb->ProcessParameters);
    if (!ProcParams32) return STATUS_NO_MEMORY;
    WowPeb->ProcessParameters = PtrToUlong(ProcParams32);
    
#ifdef _M_ARM64
    /* The guest PEB has its own page, just like its native counterpart. */
    C_ASSERT(sizeof(PEB32) < PAGE_SIZE);
    WowPeb->MaximumNumberOfHeaps = (PAGE_SIZE - sizeof(PEB32)) / sizeof(ULONG);
    WowPeb->ProcessHeaps = PtrToUlong(WowPeb + 1);
    WowPeb->HeapSegmentReserve = (ULONG)min(Peb->HeapSegmentReserve, MAXULONG);
    WowPeb->HeapSegmentCommit = (ULONG)min(Peb->HeapSegmentCommit, MAXULONG);
    WowPeb->HeapDeCommitTotalFreeThreshold = (ULONG)min(Peb->HeapDeCommitTotalFreeThreshold, MAXULONG);
    WowPeb->HeapDeCommitFreeBlockThreshold = (ULONG)min(Peb->HeapDeCommitFreeBlockThreshold, MAXULONG);
    WowPeb->MinimumStackCommit = (ULONG)min(Peb->MinimumStackCommit, MAXULONG);
    WowPeb->SessionId = Peb->SessionId;
    WowPeb->BeingDebugged = Peb->BeingDebugged;
    WowPeb->ImageProcessAffinityMask = (ULONG)Peb->ImageProcessAffinityMask;
#else
    /* FIXME: hack for process heaps */
    WowPeb->MaximumNumberOfHeaps = sizeof(FixmeProcessHeaps) / sizeof(*FixmeProcessHeaps);
    WowPeb->ProcessHeaps = PtrToUlong(FixmeProcessHeaps);
#endif
    
    WowPeb->ImageBaseAddress = PtrToUlong(Peb->ImageBaseAddress);
    
    /* PEB OS Version Data */
    WowPeb->OSMajorVersion = Peb->OSMajorVersion;
    WowPeb->OSMinorVersion = Peb->OSMinorVersion;
    WowPeb->OSBuildNumber  = Peb->OSBuildNumber;
    WowPeb->OSPlatformId   = Peb->OSPlatformId;
    
    WowPeb->NtGlobalFlag = Peb->NtGlobalFlag;
    
    WowPeb->CriticalSectionTimeout = Peb->CriticalSectionTimeout;
    WowPeb->NumberOfProcessors = Peb->NumberOfProcessors;
    
    /* Set up codepage translation data */
    /* MmCreatePeb maps the read-only tables in the 32-bit address range. */
    if ((ULONG_PTR)Peb->OemCodePageData > MAXULONG ||
        (ULONG_PTR)Peb->AnsiCodePageData > MAXULONG ||
        (ULONG_PTR)Peb->UnicodeCaseTableData > MAXULONG)
        return STATUS_INVALID_ADDRESS;
    WowPeb->OemCodePageData = PtrToUlong(Peb->OemCodePageData);
    WowPeb->AnsiCodePageData = PtrToUlong(Peb->AnsiCodePageData);
    WowPeb->UnicodeCaseTableData = PtrToUlong(Peb->UnicodeCaseTableData);
    
#ifndef _M_ARM64
    /* Change image path name */
    ProcParams32->ImagePathName.Buffer = PtrToUlong(Peb->ProcessParameters->ImagePathName.Buffer);
    ProcParams32->ImagePathName.Length = Peb->ProcessParameters->ImagePathName.Length;
    ProcParams32->ImagePathName.MaximumLength = Peb->ProcessParameters->ImagePathName.MaximumLength;
#endif
    ProcParams32->Flags |= RTL_USER_PROCESS_PARAMETERS_NORMALIZED;
    
#ifdef _M_ARM64
    NtDll32LdrpRoutine = RtlFindExportedRoutineByName(NtDll32, ImportLdrInitializeThunkStr.Buffer);
    NtDll32KiUserExceptionDispatcher = RtlFindExportedRoutineByName(NtDll32, ImportUserExceptionDispatcherStr.Buffer);
    if (!NtDll32LdrpRoutine || !NtDll32KiUserExceptionDispatcher)
        return STATUS_ENTRYPOINT_NOT_FOUND;
#else
    Status = Wow64FindDllExport(NtDll32,
                                ImportLdrInitializeThunkStr.Buffer,
                                &NtDll32LdrpRoutine);
    if (!NT_SUCCESS(Status)) 
    {
        DPRINT1("WOW64: couldn't find LdrInitializeThunk in 32-bit ntdll.dll: 0x%08lx\n",
                Status);
        return Status;
    }
    
    Status = Wow64FindDllExport(NtDll32,
                                ImportUserExceptionDispatcherStr.Buffer,
                                &NtDll32KiUserExceptionDispatcher);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("WOW64: couldn't find KiUserExceptionDispatcher in 32-bit ntdll.dll: 0x%08lx\n",
                Status);
        return Status;
    }

    /* For Wow64RestartPopEntrySList, which does nothing without them */
    if (!NT_SUCCESS(Wow64FindDllExport(NtDll32,
                                       "ExpInterlockedPopEntrySListFault",
                                       &NtDll32PopEntrySListFault)) ||
        !NT_SUCCESS(Wow64FindDllExport(NtDll32,
                                       "ExpInterlockedPopEntrySListResume",
                                       &NtDll32PopEntrySListResume)))
    {
        NtDll32PopEntrySListFault = NULL;
    }
    
#endif
    DPRINT("Getting init function ptr %p\n", NtDll32LdrpRoutine);
    return STATUS_SUCCESS;
}

#ifndef _M_ARM64
LONG
Wow64UnhandledExceptionHandler(IN PEXCEPTION_POINTERS ExceptionInfo);

static
NTSTATUS
Wow64Trampoline(PCONTEXT pContext)
{
    NTSTATUS Status;
    PCONTEXT pSavedCtx;
    CONTEXT EntryContext;

#pragma pack(push, 1)
    struct
    {
        ULONG_PTR ApcRoutine;
        ULONG_PTR SegCs;
        ULONG RetAddress32;
        ULONG ApcContext;
        ULONG SystemArgument1;
        ULONG SystemArgument2;
        I386_CONTEXT Context32;
    } EnterApc32Stack;
#pragma pack(pop)

    Wow64CopyContext64To32(&EnterApc32Stack.Context32, pContext);
    Status = Wow64TranslateEntrypoint64To32(NtCurrentProcess(),
                                            &EnterApc32Stack.Context32,
                                            pContext);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    /* Heap-allocate the app entry context and stash the pointer in a TEB
       TLS slot.  The 32-bit code's heaven's gate calls reuse parts of our
       stack frame, so every local variable is potentially corrupted by the
       time EnterApc32 returns. The TEB itself lives in a separate page. */
    pSavedCtx = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(CONTEXT));
    if (!pSavedCtx)
    {
        return STATUS_NO_MEMORY;
    }
    Wow64CopyContext32To64(pSavedCtx, &EnterApc32Stack.Context32);
    NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO] = pSavedCtx;

    EnterApc32Stack.ApcRoutine = (ULONG_PTR)NtDll32LdrpRoutine;
    EnterApc32Stack.SegCs = 0x23;
    EnterApc32Stack.RetAddress32 = 0;
    EnterApc32Stack.ApcContext = PtrToUlong(&EnterApc32Stack.Context32);
    EnterApc32Stack.SystemArgument1 = PtrToUlong(NtDll32);
    EnterApc32Stack.SystemArgument2 = 0;

    EnterApc32(&EnterApc32Stack,
               sizeof(EnterApc32Stack),
               NtCurrentTeb(),
               NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED]);

    /* Retrieve the saved context pointer from TLS -- what the local variables
       held is not reliable after the 32-bit code ran. The thread does not come
       back from NtContinue: free the block before. */
    pSavedCtx = (PCONTEXT)NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO];
    NtCurrentTeb()->TlsSlots[WOW64_TLS_WOW64INFO] = NULL;
    EntryContext = *pSavedCtx;
    RtlFreeHeap(RtlGetProcessHeap(), 0, pSavedCtx);

    /* The 32-bit loader has loaded kernel32 now, perhaps not where the
       translation found its start thunks */
    EntryContext.Rip = Wow64RebaseEntrypoints32(NtCurrentPeb32(), (ULONG)EntryContext.Rip);

    /* LdrInitializeThunk returned after init -- transfer to the
       application entry point via NtContinue. */
    NtContinue(&EntryContext, FALSE);

    /* NtContinue should never return */
    return STATUS_UNSUCCESSFUL;
}

static
VOID 
Wow64InitThread(PCONTEXT pContext)
{
    NTSTATUS Status;
    PTEB32 WowTeb = NULL;
    PPEB32 WowPeb = NULL;
    PTEB Teb = NtCurrentTeb();
    PWOW64_CPU_AREA Cpu;

    /* The kernel puts the TEB32 on the first page after the native TEB */
    WowTeb = PS_GET_TEB32_FROM_TEB(Teb);

    DPRINT1("WOW64 TEB %p, TEB %p\n", WowTeb, Teb);

    WowTeb->NtTib.Self = PtrToUlong(WowTeb);
    
    WowTeb->NtTib.StackLimit = PtrToUlong(Teb->NtTib.StackLimit);
    WowTeb->NtTib.StackBase = PtrToUlong(Teb->NtTib.StackBase);
    DPRINT1("WOW64: 64-bit StackBase=%p StackLimit=%p (truncated to 0x%lx / 0x%lx)\n",
            Teb->NtTib.StackBase, Teb->NtTib.StackLimit,
            PtrToUlong(Teb->NtTib.StackBase), PtrToUlong(Teb->NtTib.StackLimit));
    if ((ULONG_PTR)Teb->NtTib.StackBase > 0xFFFFFFFFULL)
    {
        DPRINT1("WOW64 WARNING: Stack is above 4GB! 32-bit stack access will fail!\n");
    }
    WowTeb->NtTib.ExceptionList = PtrToUlong(EXCEPTION_CHAIN_END);
    WowTeb->NtTib.Version = Teb->NtTib.Version;

    WowTeb->StaticUnicodeString.Length = 0;
    WowTeb->StaticUnicodeString.MaximumLength = sizeof(WowTeb->StaticUnicodeBuffer);
    WowTeb->StaticUnicodeString.Buffer = PtrToUlong(WowTeb->StaticUnicodeBuffer);

    Status = NtQueryInformationProcess(NtCurrentProcess(), 
                                       ProcessWow64Information, 
                                       &WowPeb, 
                                       sizeof(WowPeb), 
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT("Getting Wow64 info failed: %lx\n", Status);
        ASSERT(FALSE);
    }

    WowTeb->ProcessEnvironmentBlock = PtrToUlong(WowPeb);

    /* The kernel points this CPU's CMTEB GDT entry at our TEB32 whenever it
       switches the thread in (KiSwapContextResume), so it is right already:
       load FS from it. */
    SetupFs(0x0053);
    ASSERT(__readfsdword(FIELD_OFFSET(NT_TIB32, Self)) == PtrToUlong(WowTeb));
    DPRINT1("WOW64: FS loaded with selector 0x53, TEB32=%p\n", WowTeb);

    /* The CPU area GetThreadContext reads the 32-bit state from */
    Cpu = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Cpu));
    ASSERT(Cpu);
    if (Cpu)
        Cpu->Machine = IMAGE_FILE_MACHINE_I386;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_CPURESERVED] = Cpu;

    /* Initialize WOW64 TLS entries in the 64-bit TEB */
    NtCurrentTeb()->TlsSlots[WOW64_TLS_TEMPLIST] = NULL;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_APCLIST] = NULL;
    NtCurrentTeb()->TlsSlots[WOW64_TLS_USERCALLBACKDATA] = NULL;
    /* Non-zero disables the file system redirection (RtlWow64EnableFsRedirectionEx) */
    NtCurrentTeb()->TlsSlots[WOW64_TLS_FILESYSREDIR] = NULL;

    /* Point the 32-bit syscall dispatch (fs:[0xC0]) at the heaven's-gate thunk.
       The guest ntdll stub does `call dword ptr fs:[0xC0]` in compat mode, so this
       must be a 32-bit-callable address below 4 GB - not the 64-bit dispatcher. */
    ASSERT((((ULONG_PTR)KiWow64SystemCall32) & ~0xFFFFFFFF) == 0);
    WowTeb->WOW32Reserved = PtrToUlong(KiWow64SystemCall32);

    WowTeb->ClientId.UniqueProcess = HandleToULong(Teb->ClientId.UniqueProcess);
    WowTeb->ClientId.UniqueThread = HandleToULong(Teb->ClientId.UniqueThread);

    DPRINT1("Wow64 thread client id: %X:%X\n", WowTeb->ClientId.UniqueProcess, WowTeb->ClientId.UniqueThread);

    Status = Wow64Trampoline(pContext);
    ASSERT(NT_SUCCESS(Status));
}

void 
WINAPI 
Wow64LdrpInitialize(PCONTEXT pContext)
{
    static LONG ProcessInitialized = 0;
    NTSTATUS Status;

    if (InterlockedCompareExchange(&ProcessInitialized,
                                   1,
                                   0) == 0)
    {
        Status = Wow64InitProcess(pContext);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("WOW64: process initialization failed, terminating process: 0x%08lx\n",
                    Status);
            RtlExitUserProcess(Status);
        }
    }
    
    Wow64InitThread(pContext);
}
#else
static ULONG NTAPI
Wow64InitFexProcess(PRTL_RUN_ONCE Once, PVOID Context, PVOID *Result)
{
    NTSTATUS Status = Wow64InitProcess(Context);
    if (NT_SUCCESS(Status))
        Status = Wow64FexProcessInit();
    if (!NT_SUCCESS(Status))
        RtlExitUserProcess(Status);
    return TRUE;
}

VOID WINAPI
Wow64LdrpInitialize(PCONTEXT Context)
{
    static RTL_RUN_ONCE Once;
    NTSTATUS Status = RtlRunOnceExecuteOnce(&Once, Wow64InitFexProcess, Context, NULL);
    if (NT_SUCCESS(Status))
        Status = Wow64FexThreadInit(Context);
    RtlExitUserProcess(Status);
}
#endif
