/*
 * WoW64 processes and threads
 *
 * Copyright 2021 Alexandre Julliard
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

/* The thunks of the 32-bit process and thread system calls that wow64.c does
 * not implement itself, from Wine's dlls/wow64/process.c. */

#include "ros_wow64_private.h"


/**********************************************************************
 *           wow64_NtAlertResumeThread
 */
NTSTATUS WINAPI wow64_NtAlertResumeThread( UINT *args )
{
    HANDLE handle = get_handle( &args );
    ULONG *count = get_ptr( &args );

    return NtAlertResumeThread( handle, count );
}


/**********************************************************************
 *           wow64_NtAlertThread
 */
NTSTATUS WINAPI wow64_NtAlertThread( UINT *args )
{
    HANDLE handle = get_handle( &args );

    return NtAlertThread( handle );
}


#if (NTDDI_VERSION >= NTDDI_WIN8) /* a Win8 service in sysfuncs.h */
/**********************************************************************
 *           wow64_NtAlertThreadByThreadId
 */
NTSTATUS WINAPI wow64_NtAlertThreadByThreadId( UINT *args )
{
    HANDLE tid = get_handle( &args );

    return NtAlertThreadByThreadId( tid );
}
#endif


/**********************************************************************
 *           wow64_NtAssignProcessToJobObject
 */
NTSTATUS WINAPI wow64_NtAssignProcessToJobObject( UINT *args )
{
    HANDLE job = get_handle( &args );
    HANDLE process = get_handle( &args );

    return NtAssignProcessToJobObject( job, process );
}


#if (NTDDI_VERSION >= NTDDI_LONGHORN) /* in sysfuncs.h only from Vista */
/* The strings of parameters that are not normalized are offsets */
static UNICODE_STRING *params_str_32to64( UNICODE_STRING *str, const UNICODE_STRING32 *str32,
                                          const RTL_USER_PROCESS_PARAMETERS32 *params32 )
{
    unicode_str_32to64( str, str32 );
    if (str->Buffer && !(params32->Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED))
        str->Buffer = (WCHAR *)((ULONG_PTR)str->Buffer + (ULONG_PTR)params32);
    return str;
}


static NTSTATUS process_params_32to64( RTL_USER_PROCESS_PARAMETERS **params,
                                       const RTL_USER_PROCESS_PARAMETERS32 *params32 )
{
    UNICODE_STRING image, dllpath, curdir, cmdline, title, desktop, shell, runtime;
    RTL_USER_PROCESS_PARAMETERS *ret;
    NTSTATUS status;

    *params = NULL;
    if (!params32) return STATUS_SUCCESS;

    status = RtlCreateProcessParameters( &ret, params_str_32to64( &image, &params32->ImagePathName, params32 ),
                                         params_str_32to64( &dllpath, &params32->DllPath, params32 ),
                                         params_str_32to64( &curdir, &params32->CurrentDirectory.DosPath, params32 ),
                                         params_str_32to64( &cmdline, &params32->CommandLine, params32 ),
                                         ULongToPtr( params32->Environment ),
                                         params_str_32to64( &title, &params32->WindowTitle, params32 ),
                                         params_str_32to64( &desktop, &params32->DesktopInfo, params32 ),
                                         params_str_32to64( &shell, &params32->ShellInfo, params32 ),
                                         params_str_32to64( &runtime, &params32->RuntimeData, params32 ) );
    if (status) return status;
    RtlNormalizeProcessParams( ret );

    ret->Flags              = params32->Flags | RTL_USER_PROCESS_PARAMETERS_NORMALIZED;
    ret->DebugFlags         = params32->DebugFlags;
    ret->ConsoleHandle      = LongToHandle( params32->ConsoleHandle );
    ret->ConsoleFlags       = params32->ConsoleFlags;
    ret->StandardInput      = LongToHandle( params32->StandardInput );
    ret->StandardOutput     = LongToHandle( params32->StandardOutput );
    ret->StandardError      = LongToHandle( params32->StandardError );
    ret->StartingX          = params32->StartingX;
    ret->StartingY          = params32->StartingY;
    ret->CountX             = params32->CountX;
    ret->CountY             = params32->CountY;
    ret->CountCharsX        = params32->CountCharsX;
    ret->CountCharsY        = params32->CountCharsY;
    ret->FillAttribute      = params32->FillAttribute;
    ret->WindowFlags        = params32->WindowFlags;
    ret->ShowWindowFlags    = params32->ShowWindowFlags;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    ret->EnvironmentVersion = params32->EnvironmentVersion;
#endif
    if (!params32->Environment) ret->Environment = NULL;
    *params = ret;
    return STATUS_SUCCESS;
}


static void put_ps_create_info( PS_CREATE_INFO32 *info32, const PS_CREATE_INFO *info )
{
    info32->State = info->State;
    switch (info->State)
    {
    case PsCreateInitialState:
        info32->InitState.InitFlags            = info->InitState.InitFlags;
        info32->InitState.AdditionalFileAccess = info->InitState.AdditionalFileAccess;
        break;
    case PsCreateFailOnSectionCreate:
        info32->FailSection.FileHandle = HandleToLong( info->FailSection.FileHandle );
        break;
    case PsCreateFailExeFormat:
        info32->ExeFormat.DllCharacteristics = info->ExeFormat.DllCharacteristics;
        break;
    case PsCreateFailExeName:
        info32->ExeName.IFEOKey = HandleToLong( info->ExeName.IFEOKey );
        break;
    case PsCreateSuccess:
        info32->SuccessState.OutputFlags                 = info->SuccessState.OutputFlags;
        info32->SuccessState.FileHandle                  = HandleToLong( info->SuccessState.FileHandle );
        info32->SuccessState.SectionHandle               = HandleToLong( info->SuccessState.SectionHandle );
        info32->SuccessState.UserProcessParametersNative = info->SuccessState.UserProcessParametersNative;
        info32->SuccessState.UserProcessParametersWow64  = info->SuccessState.UserProcessParametersWow64;
        info32->SuccessState.CurrentParameterFlags       = info->SuccessState.CurrentParameterFlags;
        info32->SuccessState.PebAddressNative            = info->SuccessState.PebAddressNative;
        info32->SuccessState.PebAddressWow64             = info->SuccessState.PebAddressWow64;
        info32->SuccessState.ManifestAddress             = info->SuccessState.ManifestAddress;
        info32->SuccessState.ManifestSize                = info->SuccessState.ManifestSize;
        break;
    default:
        break;
    }
}


static PS_ATTRIBUTE_LIST *ps_attributes_32to64( PS_ATTRIBUTE_LIST **attr, const PS_ATTRIBUTE_LIST32 *attr32 )
{
    PS_ATTRIBUTE_LIST *ret;
    ULONG i, count;

    *attr = NULL;
    if (!attr32) return NULL;
    if (attr32->TotalLength < sizeof(*attr32)) RtlRaiseStatus( STATUS_INVALID_PARAMETER );
    count = (attr32->TotalLength - sizeof(attr32->TotalLength)) / sizeof(PS_ATTRIBUTE32);
    ret = Wow64AllocateTemp( FIELD_OFFSET(PS_ATTRIBUTE_LIST, Attributes[count]) );
    ret->TotalLength = FIELD_OFFSET( PS_ATTRIBUTE_LIST, Attributes[count] );
    for (i = 0; i < count; i++)
    {
        ret->Attributes[i].Attribute    = attr32->Attributes[i].Attribute;
        ret->Attributes[i].Size         = attr32->Attributes[i].Size;
        ret->Attributes[i].Value        = attr32->Attributes[i].Value;
        ret->Attributes[i].ReturnLength = NULL;
        switch (ret->Attributes[i].Attribute)
        {
        case PS_ATTRIBUTE_IMAGE_NAME:
            {
                OBJECT_ATTRIBUTES attr;
                UNICODE_STRING path;

                path.Length = path.MaximumLength = ret->Attributes[i].Size;
                path.Buffer = ret->Attributes[i].ValuePtr;
                InitializeObjectAttributes( &attr, &path, OBJ_CASE_INSENSITIVE, 0, 0 );
                if (GetFileRedirect( &attr ))
                {
                    ret->Attributes[i].Size = attr.ObjectName->Length;
                    ret->Attributes[i].ValuePtr = attr.ObjectName->Buffer;
                }
            }
            break;
        case PS_ATTRIBUTE_HANDLE_LIST:
        case PS_ATTRIBUTE_JOB_LIST:
            {
                ULONG j, handles_count = attr32->Attributes[i].Size / sizeof(ULONG);

                ret->Attributes[i].Size     = handles_count * sizeof(HANDLE);
                ret->Attributes[i].ValuePtr = Wow64AllocateTemp( ret->Attributes[i].Size );
                for (j = 0; j < handles_count; j++)
                    ((HANDLE *)ret->Attributes[i].ValuePtr)[j] =
                        LongToHandle( ((LONG *)ULongToPtr(attr32->Attributes[i].Value))[j] );
            }
            break;
        case PS_ATTRIBUTE_PARENT_PROCESS:
        case PS_ATTRIBUTE_DEBUG_PORT:
        case PS_ATTRIBUTE_TOKEN:
            ret->Attributes[i].Size     = sizeof(HANDLE);
            ret->Attributes[i].ValuePtr = LongToHandle( attr32->Attributes[i].Value );
            break;
        case PS_ATTRIBUTE_CLIENT_ID:
            ret->Attributes[i].Size     = sizeof(CLIENT_ID);
            ret->Attributes[i].ValuePtr = Wow64AllocateTemp( ret->Attributes[i].Size );
            break;
        case PS_ATTRIBUTE_IMAGE_INFO:
            ret->Attributes[i].Size     = sizeof(SECTION_IMAGE_INFORMATION);
            ret->Attributes[i].ValuePtr = Wow64AllocateTemp( ret->Attributes[i].Size );
            break;
        case PS_ATTRIBUTE_TEB_ADDRESS:
            ret->Attributes[i].Size     = sizeof(TEB *);
            ret->Attributes[i].ValuePtr = Wow64AllocateTemp( ret->Attributes[i].Size );
            *(TEB **)ret->Attributes[i].ValuePtr = NULL;
            break;
        }
    }
    *attr = ret;
    return ret;
}


#ifdef __REACTOS__
/* The attribute list of wow64_NtCreateProcessEx */
void *Wow64ConvertAttributeList( const void *attr32 )
{
    PS_ATTRIBUTE_LIST *attr;

    return ps_attributes_32to64( &attr, attr32 );
}
#endif

static void put_ps_attributes( PS_ATTRIBUTE_LIST32 *attr32, const PS_ATTRIBUTE_LIST *attr )
{
    ULONG i;

    if (!attr32) return;
    for (i = 0; i < (attr32->TotalLength - sizeof(attr32->TotalLength)) / sizeof(PS_ATTRIBUTE32); i++)
    {
        switch (attr->Attributes[i].Attribute)
        {
        case PS_ATTRIBUTE_CLIENT_ID:
        {
            CLIENT_ID32 id32;
            ULONG size = min( attr32->Attributes[i].Size, sizeof(id32) );
            put_client_id( &id32, attr->Attributes[i].ValuePtr );
            memcpy( ULongToPtr( attr32->Attributes[i].Value ), &id32, size );
            if (attr32->Attributes[i].ReturnLength)
                *(ULONG *)ULongToPtr(attr32->Attributes[i].ReturnLength) = size;
            break;
        }
        case PS_ATTRIBUTE_IMAGE_INFO:
        {
            SECTION_IMAGE_INFORMATION32 info32;
            ULONG size = min( attr32->Attributes[i].Size, sizeof(info32) );
            put_section_image_info( &info32, attr->Attributes[i].ValuePtr );
            memcpy( ULongToPtr( attr32->Attributes[i].Value ), &info32, size );
            if (attr32->Attributes[i].ReturnLength)
                *(ULONG *)ULongToPtr(attr32->Attributes[i].ReturnLength) = size;
            break;
        }
        case PS_ATTRIBUTE_TEB_ADDRESS:
        {
            TEB **teb = attr->Attributes[i].ValuePtr;
            ULONG teb32 = *teb ? PtrToUlong( *teb ) + 0x2000 : 0;
            ULONG size = min( attr32->Attributes[i].Size, sizeof(teb32) );
            memcpy( ULongToPtr( attr32->Attributes[i].Value ), &teb32, size );
            if (attr32->Attributes[i].ReturnLength)
                *(ULONG *)ULongToPtr(attr32->Attributes[i].ReturnLength) = size;
            break;
        }
        }
    }
}


/**********************************************************************
 *           wow64_NtCreateUserProcess
 */
NTSTATUS WINAPI wow64_NtCreateUserProcess( UINT *args )
{
    ULONG *process_handle_ptr = get_ptr( &args );
    ULONG *thread_handle_ptr = get_ptr( &args );
    ACCESS_MASK process_access = get_ulong( &args );
    ACCESS_MASK thread_access = get_ulong( &args );
    OBJECT_ATTRIBUTES32 *process_attr32 = get_ptr( &args );
    OBJECT_ATTRIBUTES32 *thread_attr32 = get_ptr( &args );
    ULONG process_flags = get_ulong( &args );
    ULONG thread_flags = get_ulong( &args );
    RTL_USER_PROCESS_PARAMETERS32 *params32 = get_ptr( &args );
    PS_CREATE_INFO32 *info32 = get_ptr( &args );
    PS_ATTRIBUTE_LIST32 *attr32 = get_ptr( &args );

    struct object_attr64 process_attr, thread_attr;
    RTL_USER_PROCESS_PARAMETERS *params;
    PS_CREATE_INFO info;
    PS_ATTRIBUTE_LIST *attr;
    HANDLE process_handle = 0, thread_handle = 0;

    NTSTATUS status;

    *process_handle_ptr = *thread_handle_ptr = 0;

    memset( &info, 0, sizeof(info) );
    info.Size = sizeof(info);
    info.State = info32->State;
    if (info.State == PsCreateInitialState)
    {
        info.InitState.InitFlags            = info32->InitState.InitFlags;
        info.InitState.AdditionalFileAccess = info32->InitState.AdditionalFileAccess;
    }
    ps_attributes_32to64( &attr, attr32 );
    if ((status = process_params_32to64( &params, params32 ))) return status;

    status = NtCreateUserProcess( &process_handle, &thread_handle, process_access, thread_access,
                                  objattr_32to64( &process_attr, process_attr32 ),
                                  objattr_32to64( &thread_attr, thread_attr32 ),
                                  process_flags, thread_flags,
                                  params, &info, attr );
    if (params) RtlDestroyProcessParameters( params );
    put_handle( process_handle_ptr, process_handle );
    put_handle( thread_handle_ptr, thread_handle );
    put_ps_create_info( info32, &info );
    if (NT_SUCCESS(status)) put_ps_attributes( attr32, attr );
    return status;
}
#endif


/**********************************************************************
 *           wow64_NtDebugActiveProcess
 */
NTSTATUS WINAPI wow64_NtDebugActiveProcess( UINT *args )
{
    HANDLE process = get_handle( &args );
    HANDLE debug = get_handle( &args );

    return NtDebugActiveProcess( process, debug );
}


/**********************************************************************
 *           wow64_NtGetNextProcess
 */
NTSTATUS WINAPI wow64_NtGetNextProcess( UINT *args )
{
    HANDLE process = get_handle( &args );
    ACCESS_MASK access = get_ulong( &args );
    ULONG attributes = get_ulong( &args );
    ULONG flags = get_ulong( &args );
    ULONG *handle_ptr = get_ptr( &args );

    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtGetNextProcess( process, access, attributes, flags, &handle );
    put_handle( handle_ptr, handle );
    return status;
}


/**********************************************************************
 *           wow64_NtGetNextThread
 */
NTSTATUS WINAPI wow64_NtGetNextThread( UINT *args )
{
    HANDLE process = get_handle( &args );
    HANDLE thread = get_handle( &args );
    ACCESS_MASK access = get_ulong( &args );
    ULONG attributes = get_ulong( &args );
    ULONG flags = get_ulong( &args );
    ULONG *handle_ptr = get_ptr( &args );

    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtGetNextThread( process, thread, access, attributes, flags, &handle );
    put_handle( handle_ptr, handle );
    return status;
}


/**********************************************************************
 *           wow64_NtIsProcessInJob
 */
NTSTATUS WINAPI wow64_NtIsProcessInJob( UINT *args )
{
    HANDLE process = get_handle( &args );
    HANDLE job = get_handle( &args );

    return NtIsProcessInJob( process, job );
}


/**********************************************************************
 *           wow64_NtQueueApcThread
 */
NTSTATUS WINAPI wow64_NtQueueApcThread( UINT *args )
{
    HANDLE handle = get_handle( &args );
    ULONG func = get_ulong( &args );
    ULONG arg1 = get_ulong( &args );
    ULONG arg2 = get_ulong( &args );
    ULONG arg3 = get_ulong( &args );

    return NtQueueApcThread( handle, apc_32to64( func ), apc_param_32to64( func, arg1 ),
                             ULongToPtr( arg2 ), ULongToPtr( arg3 ) );
}


/**********************************************************************
 *           wow64_NtRemoveProcessDebug
 */
NTSTATUS WINAPI wow64_NtRemoveProcessDebug( UINT *args )
{
    HANDLE process = get_handle( &args );
    HANDLE debug = get_handle( &args );

    return NtRemoveProcessDebug( process, debug );
}


/**********************************************************************
 *           wow64_NtResumeProcess
 */
NTSTATUS WINAPI wow64_NtResumeProcess( UINT *args )
{
    HANDLE handle = get_handle( &args );

    return NtResumeProcess( handle );
}


/**********************************************************************
 *           wow64_NtSetThreadExecutionState
 */
NTSTATUS WINAPI wow64_NtSetThreadExecutionState( UINT *args )
{
    EXECUTION_STATE new_state = get_ulong( &args );
    EXECUTION_STATE *old_state = get_ptr( &args );

    return NtSetThreadExecutionState( new_state, old_state );
}


/**********************************************************************
 *           wow64_NtSuspendProcess
 */
NTSTATUS WINAPI wow64_NtSuspendProcess( UINT *args )
{
    HANDLE handle = get_handle( &args );

    return NtSuspendProcess( handle );
}


#if (NTDDI_VERSION >= NTDDI_WIN8) /* a Win8 service in sysfuncs.h */
/**********************************************************************
 *           wow64_NtWaitForAlertByThreadId
 */
NTSTATUS WINAPI wow64_NtWaitForAlertByThreadId( UINT *args )
{
    const void *address = get_ptr( &args );
    const LARGE_INTEGER *timeout = get_ptr( &args );

    return NtWaitForAlertByThreadId( (PVOID)address, (PLARGE_INTEGER)timeout );
}
#endif


/* Same layouts in both worlds */

/**********************************************************************
 *           wow64_NtGetCurrentProcessorNumberEx
 */
NTSTATUS WINAPI wow64_NtGetCurrentProcessorNumberEx( UINT *args )
{
    PROCESSOR_NUMBER *number = get_ptr( &args );

#if defined(__REACTOS__) && (DLL_EXPORT_VERSION < 0xA00)
    /* ntdll exports NtGetCurrentProcessorNumberEx from NT 10 on only; no 32-bit caller can reach this */
    (void)number;
    return STATUS_NOT_IMPLEMENTED;
#else
    return NtGetCurrentProcessorNumberEx( number );
#endif
}


/**********************************************************************
 *           wow64_NtImpersonateThread
 */
NTSTATUS WINAPI wow64_NtImpersonateThread( UINT *args )
{
    HANDLE server = get_handle( &args );
    HANDLE client = get_handle( &args );
    SECURITY_QUALITY_OF_SERVICE *qos = get_ptr( &args );

    return NtImpersonateThread( server, client, qos );
}


/**********************************************************************
 *           wow64_NtFlushWriteBuffer
 */
NTSTATUS WINAPI wow64_NtFlushWriteBuffer( UINT *args )
{
    return NtFlushWriteBuffer();
}
