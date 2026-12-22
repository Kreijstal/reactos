/*
 * PROJECT:     ReactOS Kerberos security package
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     LSA authentication package glue: lsasrv entry points, the
 *              per-logon-session ticket caches, the registry-backed krb5
 *              profile and the SSPI calls of the secur32 front end
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "kerberos.h"

#include <stdio.h>
#include <kerbssp.h>
#include <krb5/krb5.h>
#include <profile.h>

WINE_DEFAULT_DEBUG_CHANNEL(kerberos);

/* MIT krb5 (win_glue.c does this for its DLLs) */
void krb5int_thread_support_init__auxinit(void);
void com_err_initialize__auxinit(void);
void profile_library_initializer__auxinit(void);
void krb5int_lib_init__auxinit(void);
void gssint_mechglue_init__auxinit(void);
void krb5int_thread_detach_hook(void);
extern profile_t krb5int_reactos_default_profile;

NTSTATUS NTAPI SpLsaModeInitialize(ULONG, PULONG, PSECPKG_FUNCTION_TABLE *, PULONG);
NTSTATUS NTAPI SpUserModeInitialize(ULONG, PULONG, PSECPKG_USER_FUNCTION_TABLE *, PULONG);

/* lsasrv hands every package the head of LSA_SECPKG_FUNCTION_TABLE */
static PLSA_SECPKG_FUNCTION_TABLE LsaFunctions;
static PSECPKG_FUNCTION_TABLE KerbTable;
static PSECPKG_USER_FUNCTION_TABLE KerbUserTable;

/* The package call in progress (lsasrv serves one at a time; the lock
 * keeps it so). Local calls are the SSPI ones from the secur32 front end:
 * their buffers were already copied into lsass. */
static struct
{
    BOOL Local;
    PLSA_CLIENT_REQUEST Request;
    LUID LogonId;
    ULONG ProcessId;
    WCHAR RealmHint[256];
} KerbCall;

static CRITICAL_SECTION KerbLock;

/* Handles given to front ends, and whose they are */
typedef struct _KERB_HANDLE
{
    struct list Entry;
    LSA_SEC_HANDLE Handle;      /* what the front end holds */
    LSA_SEC_HANDLE Package;     /* the package's handle; 0 while deferred */
    ULONG ProcessId;
    BOOL IsContext;
    BOOL Deferred;              /* default credentials not acquired yet */
    ULONG CredentialUse;
    WCHAR Realm[256];
} KERB_HANDLE;

static struct list KerbHandles = LIST_INIT(KerbHandles);

/* LSA functions as seen by krb5_ap.c *************************************/

static NTSTATUS NTAPI
KerbAllocateClientBuffer(PLSA_CLIENT_REQUEST Request, ULONG Length, PVOID *Buffer)
{
    if (KerbCall.Local)
    {
        *Buffer = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, max(Length, 1));
        return *Buffer ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }
    return LsaFunctions->AllocateClientBuffer(Request ? Request : KerbCall.Request, Length, Buffer);
}

static NTSTATUS NTAPI
KerbFreeClientBuffer(PLSA_CLIENT_REQUEST Request, PVOID Buffer)
{
    if (KerbCall.Local)
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        return STATUS_SUCCESS;
    }
    return LsaFunctions->FreeClientBuffer(Request ? Request : KerbCall.Request, Buffer);
}

static NTSTATUS NTAPI
KerbCopyToClientBuffer(PLSA_CLIENT_REQUEST Request, ULONG Length, PVOID ClientBase, PVOID Buffer)
{
    if (KerbCall.Local)
    {
        memcpy(ClientBase, Buffer, Length);
        return STATUS_SUCCESS;
    }
    return LsaFunctions->CopyToClientBuffer(Request ? Request : KerbCall.Request, Length, ClientBase, Buffer);
}

static NTSTATUS NTAPI
KerbCopyFromClientBuffer(PLSA_CLIENT_REQUEST Request, ULONG Length, PVOID Buffer, PVOID ClientBase)
{
    if (KerbCall.Local)
    {
        memcpy(Buffer, ClientBase, Length);
        return STATUS_SUCCESS;
    }
    return LsaFunctions->CopyFromClientBuffer(Request ? Request : KerbCall.Request, Length, Buffer, ClientBase);
}

static NTSTATUS NTAPI
KerbMapBuffer(PSecBuffer InputBuffer, PSecBuffer OutputBuffer)
{
    /* Every buffer of a local call is in lsass already */
    *OutputBuffer = *InputBuffer;
    return STATUS_SUCCESS;
}

static BOOLEAN NTAPI
KerbGetCallInfo(PSECPKG_CALL_INFO Info)
{
    if (KerbCall.Local)
    {
        /* Marshalled by the front end: no 32-bit layouts to care about */
        RtlZeroMemory(Info, sizeof(*Info));
        Info->ProcessId = KerbCall.ProcessId;
        Info->CallCount = 1;
        return TRUE;
    }
    return LsaFunctions->GetCallInfo(Info);
}

static PVOID NTAPI
KerbAllocateLsaHeap(ULONG Length)
{
    return LsaFunctions->AllocateLsaHeap(Length);
}

static VOID NTAPI
KerbFreeLsaHeap(PVOID Base)
{
    LsaFunctions->FreeLsaHeap(Base);
}

LSA_SECPKG_FUNCTION_TABLE KerbLocalLsaFunctions;

/* Per-call identity *******************************************************/

static NTSTATUS
KerbBeginCall(PLSA_CLIENT_REQUEST Request)
{
    SECPKG_CLIENT_INFO ClientInfo;
    NTSTATUS Status;

    Status = LsaFunctions->GetClientInfo(&ClientInfo);
    if (!NT_SUCCESS(Status))
        return Status;

    EnterCriticalSection(&KerbLock);
    KerbCall.Local = FALSE;
    KerbCall.Request = Request;
    KerbCall.LogonId = ClientInfo.LogonId;
    KerbCall.ProcessId = ClientInfo.ProcessID;
    KerbCall.RealmHint[0] = 0;
    return STATUS_SUCCESS;
}

static VOID
KerbEndCall(VOID)
{
    KerbCall.Local = FALSE;
    KerbCall.Request = NULL;
    LeaveCriticalSection(&KerbLock);
}

static void
KerbLogonCacheName(const LUID *LogonId, char *Name, size_t Size)
{
    snprintf(Name, Size, "MEMORY:krb5cc_%08lx%08lx", LogonId->HighPart, LogonId->LowPart);
}

/* The krb5 profile, from the registry ************************************/

static const WCHAR LsaKerberosKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Lsa\\Kerberos";

static char *
KerbWideToUtf8(const WCHAR *String, int Length)
{
    int Size = WideCharToMultiByte(CP_UTF8, 0, String, Length, NULL, 0, NULL, NULL);
    char *Result = malloc(Size + 1);

    if (Result)
    {
        WideCharToMultiByte(CP_UTF8, 0, String, Length, Result, Size, NULL, NULL);
        Result[Size] = 0;
    }
    return Result;
}

static char **
KerbMakeValues(const char *Value)
{
    char **Values = calloc(2, sizeof(char *));

    if (Values && !(Values[0] = strdup(Value)))
    {
        free(Values);
        return NULL;
    }
    return Values;
}

/* The default realm: the primary DNS domain of the machine, which is the
 * realm of the domain it belongs to; failing that the realm the caller's
 * credentials came from */
static BOOL
KerbGetDefaultRealm(WCHAR *Realm, DWORD Size)
{
    static const WCHAR *Values[] = { L"NV Domain", L"Domain" };
    DWORD Length, i;

    for (i = 0; i < ARRAYSIZE(Values); i++)
    {
        Length = Size * sizeof(WCHAR);
        if (!RegGetValueW(HKEY_LOCAL_MACHINE,
                          L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters",
                          Values[i], RRF_RT_REG_SZ, NULL, Realm, &Length) && Realm[0])
        {
            CharUpperW(Realm);
            return TRUE;
        }
    }
    if (KerbCall.RealmHint[0])
    {
        lstrcpynW(Realm, KerbCall.RealmHint, Size);
        return TRUE;
    }
    return FALSE;
}

/* [realms] REALM kdc: what ksetup /addkdc stores */
static char **
KerbGetRealmKdcs(const char *Realm)
{
    WCHAR Key[512], *Kdcs, *Kdc;
    DWORD Length = 0, Count = 0, i = 0;
    char **Values;
    int n;

    n = _snwprintf(Key, ARRAYSIZE(Key) - 1, L"%s\\Domains\\%S", LsaKerberosKey, Realm);
    if (n < 0)
        return NULL;
    Key[ARRAYSIZE(Key) - 1] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, Key, L"KdcNames", RRF_RT_REG_MULTI_SZ, NULL, NULL, &Length))
        return NULL;
    if (!(Kdcs = malloc(Length)))
        return NULL;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, Key, L"KdcNames", RRF_RT_REG_MULTI_SZ, NULL, Kdcs, &Length))
    {
        free(Kdcs);
        return NULL;
    }
    for (Kdc = Kdcs; *Kdc; Kdc += wcslen(Kdc) + 1)
        Count++;
    Values = calloc(Count + 1, sizeof(char *));
    if (Values)
    {
        for (Kdc = Kdcs; *Kdc; Kdc += wcslen(Kdc) + 1)
        {
            if ((Values[i] = KerbWideToUtf8(Kdc, -1)))
                i++;
        }
    }
    free(Kdcs);
    if (Values && !i)
    {
        free(Values);
        Values = NULL;
    }
    return Values;
}

static DWORD
KerbGetParameter(const WCHAR *Name, DWORD Default)
{
    DWORD Value, Length = sizeof(Value);

    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Lsa\\Kerberos\\Parameters",
                     Name, RRF_RT_REG_DWORD, NULL, &Value, &Length))
        return Default;
    return Value;
}

static long
KerbProfileGetValues(void *CbData, const char *const *Names, char ***Values)
{
    char Buffer[256];
    WCHAR Realm[256];

    *Values = NULL;
    if (!Names[0] || !Names[1])
        return PROF_NO_RELATION;

    if (!strcmp(Names[0], "libdefaults") && !Names[2])
    {
        const char *Name = Names[1];

        if (!strcmp(Name, "default_realm"))
        {
            if (!KerbGetDefaultRealm(Realm, ARRAYSIZE(Realm)))
                return PROF_NO_RELATION;
            WideCharToMultiByte(CP_UTF8, 0, Realm, -1, Buffer, sizeof(Buffer), NULL, NULL);
            *Values = KerbMakeValues(Buffer);
        }
        else if (!strcmp(Name, "default_ccache_name"))
        {
            KerbLogonCacheName(&KerbCall.LogonId, Buffer, sizeof(Buffer));
            *Values = KerbMakeValues(Buffer);
        }
        else if (!strcmp(Name, "dns_lookup_kdc"))
            *Values = KerbMakeValues("true");
        else if (!strcmp(Name, "dns_lookup_realm") ||
                 !strcmp(Name, "rdns") ||
                 !strcmp(Name, "dns_canonicalize_hostname"))
            *Values = KerbMakeValues("false");
        else if (!strcmp(Name, "allow_rc4"))
            *Values = KerbMakeValues("true");
        else if (!strcmp(Name, "udp_preference_limit"))
        {
            /* Windows sends larger requests over TCP the same way */
            snprintf(Buffer, sizeof(Buffer), "%lu", KerbGetParameter(L"MaxPacketSize", 1465));
            *Values = KerbMakeValues(Buffer);
        }
        else if (!strcmp(Name, "clockskew"))
        {
            snprintf(Buffer, sizeof(Buffer), "%lu", KerbGetParameter(L"SkewTime", 5) * 60);
            *Values = KerbMakeValues(Buffer);
        }
        else
            return PROF_NO_RELATION;
        return *Values ? 0 : ENOMEM;
    }

    if (!strcmp(Names[0], "realms") && Names[2] && !strcmp(Names[2], "kdc") && !Names[3])
    {
        *Values = KerbGetRealmKdcs(Names[1]);
        return *Values ? 0 : PROF_NO_RELATION;
    }

    return PROF_NO_RELATION;
}

static void
KerbProfileFreeValues(void *CbData, char **Values)
{
    char **Value;

    if (!Values)
        return;
    for (Value = Values; *Value; Value++)
        free(*Value);
    free(Values);
}

static struct profile_vtable KerbProfileVtable =
{
    1,
    KerbProfileGetValues,
    KerbProfileFreeValues,
};

/* Ticket caches of logon sessions ****************************************/

static VOID
KerbDestroyLogonCache(const LUID *LogonId)
{
    krb5_context Context;
    krb5_ccache Cache;
    char Name[64];

    KerbLogonCacheName(LogonId, Name, sizeof(Name));
    if (krb5_init_context(&Context))
        return;
    if (!krb5_cc_resolve(Context, Name, &Cache))
        krb5_cc_destroy(Context, Cache);
    krb5_free_context(Context);
}

/* Handles ******************************************************************/

static KERB_HANDLE *
KerbFindHandle(ULONGLONG Handle, BOOL IsContext)
{
    KERB_HANDLE *Entry;

    LIST_FOR_EACH_ENTRY(Entry, &KerbHandles, KERB_HANDLE, Entry)
    {
        if (Entry->Handle == (LSA_SEC_HANDLE)Handle && Entry->IsContext == IsContext &&
            Entry->ProcessId == KerbCall.ProcessId)
            return Entry;
    }
    return NULL;
}

static BOOL
KerbAddHandle(LSA_SEC_HANDLE Handle, BOOL IsContext, const WCHAR *Realm)
{
    KERB_HANDLE *Entry;

    if (KerbFindHandle(Handle, IsContext))
        return TRUE;
    if (!(Entry = calloc(1, sizeof(*Entry))))
        return FALSE;
    Entry->Handle = Entry->Package = Handle;
    Entry->IsContext = IsContext;
    Entry->ProcessId = KerbCall.ProcessId;
    if (Realm)
        lstrcpynW(Entry->Realm, Realm, ARRAYSIZE(Entry->Realm));
    list_add_tail(&KerbHandles, &Entry->Entry);
    return TRUE;
}

static VOID
KerbRemoveHandle(KERB_HANDLE *Entry)
{
    list_remove(&Entry->Entry);
    free(Entry);
}

/* The SSPI calls of the front end ****************************************/

typedef struct _KERB_SSP_CALL
{
    const KERB_SSP_REQUEST *Request;
    ULONG RequestLength;
    SecBuffer InBuffers[KERB_SSP_MAX_BUFFERS];
    PVOID InBytes[KERB_SSP_MAX_BUFFERS];    /* what InBuffers had before the call */
    SecBufferDesc InDesc;
    UNICODE_STRING Target;
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    /* reply */
    KERB_SSP_RESPONSE Response;
    SecBuffer *OutBuffers;
    ULONG OutCount;
    PVOID Data;
    ULONG DataLength;
} KERB_SSP_CALL;

static BOOL
KerbGetBytes(const KERB_SSP_CALL *Call, ULONG Offset, ULONG Length, PVOID *Bytes)
{
    if (Offset > Call->RequestLength || Length > Call->RequestLength - Offset)
        return FALSE;
    *Bytes = (PBYTE)Call->Request + Offset;
    return TRUE;
}

static BOOL
KerbGetString(const KERB_SSP_CALL *Call, const KERB_SSP_STRING *String, UNICODE_STRING *Result)
{
    PVOID Bytes;

    RtlZeroMemory(Result, sizeof(*Result));
    if (!String->Length)
        return TRUE;
    if (String->Length > MAXUSHORT - sizeof(WCHAR) || (String->Length & 1) ||
        !KerbGetBytes(Call, String->Offset, String->Length, &Bytes))
        return FALSE;
    Result->Buffer = Bytes;
    Result->Length = Result->MaximumLength = (USHORT)String->Length;
    return TRUE;
}

/* The request buffers, copied: the package writes to them */
static NTSTATUS
KerbGetBuffers(KERB_SSP_CALL *Call)
{
    const KERB_SSP_REQUEST *Request = Call->Request;
    PVOID Bytes;
    ULONG i;

    if (Request->BufferCount > KERB_SSP_MAX_BUFFERS)
        return SEC_E_INVALID_TOKEN;
    for (i = 0; i < Request->BufferCount; i++)
    {
        const KERB_SSP_BUFFER *Buffer = &Request->Buffers[i];

        if (!KerbGetBytes(Call, Buffer->Offset, Buffer->Length, &Bytes))
            return SEC_E_INVALID_TOKEN;
        Call->InBuffers[i].BufferType = Buffer->BufferType;
        Call->InBuffers[i].cbBuffer = Buffer->Length;
        Call->InBuffers[i].pvBuffer = Call->InBytes[i] = malloc(max(Buffer->Length, 1));
        if (!Call->InBuffers[i].pvBuffer)
            return SEC_E_INSUFFICIENT_MEMORY;
        memcpy(Call->InBuffers[i].pvBuffer, Bytes, Buffer->Length);
    }
    Call->InDesc.ulVersion = SECBUFFER_VERSION;
    Call->InDesc.cBuffers = Request->BufferCount;
    Call->InDesc.pBuffers = Call->InBuffers;
    return SEC_E_OK;
}

static VOID
KerbFreeBuffers(KERB_SSP_CALL *Call)
{
    ULONG i;

    /* not InBuffers: unsealing a stream points its data buffer into it */
    for (i = 0; i < KERB_SSP_MAX_BUFFERS; i++)
        free(Call->InBytes[i]);
}

static NTSTATUS
KerbSendResponse(KERB_SSP_CALL *Call, PVOID *ReturnBuffer, PULONG ReturnLength)
{
    const SecBuffer *Stream = NULL;
    KERB_SSP_RESPONSE *Response;
    ULONG Size, Offset, i;
    PVOID ClientBuffer;
    NTSTATUS Status;
    int StreamIndex;

    if (Call->OutCount > KERB_SSP_MAX_BUFFERS)
        return STATUS_INTERNAL_ERROR;

    StreamIndex = -1;
    for (i = 0; i < Call->OutCount; i++)
    {
        if ((Call->OutBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_STREAM)
        {
            Stream = &Call->OutBuffers[i];
            StreamIndex = i;
        }
    }

    Size = sizeof(*Response) + Call->DataLength;
    for (i = 0; i < Call->OutCount; i++)
        Size += Call->OutBuffers[i].cbBuffer;

    if (!(Response = calloc(1, Size)))
        return STATUS_NO_MEMORY;
    *Response = Call->Response;
    Response->MessageType = Call->Request->MessageType;
    Offset = sizeof(*Response);
    if (Call->DataLength)
    {
        Response->Data.Offset = Offset;
        Response->Data.Length = Call->DataLength;
        memcpy((PBYTE)Response + Offset, Call->Data, Call->DataLength);
        Offset += Call->DataLength;
    }
    Response->BufferCount = Call->OutCount;
    for (i = 0; i < Call->OutCount; i++)
    {
        const SecBuffer *Buffer = &Call->OutBuffers[i];
        KERB_SSP_BUFFER *Out = &Response->Buffers[i];

        Out->BufferType = Buffer->BufferType;
        Out->Length = Buffer->cbBuffer;
        if (Stream && (int)i != StreamIndex && Buffer->pvBuffer >= Stream->pvBuffer &&
            (PBYTE)Buffer->pvBuffer + Buffer->cbBuffer <= (PBYTE)Stream->pvBuffer + Stream->cbBuffer)
        {
            Out->Flags = KERB_SSP_BUFFER_IN_STREAM;
            Out->StreamOffset = (ULONG)((PBYTE)Buffer->pvBuffer - (PBYTE)Stream->pvBuffer);
            continue;
        }
        Out->Offset = Offset;
        if (Buffer->cbBuffer)
            memcpy((PBYTE)Response + Offset, Buffer->pvBuffer, Buffer->cbBuffer);
        Offset += Buffer->cbBuffer;
    }

    Status = LsaFunctions->AllocateClientBuffer(KerbCall.Request, Offset, &ClientBuffer);
    if (NT_SUCCESS(Status))
    {
        Status = LsaFunctions->CopyToClientBuffer(KerbCall.Request, Offset, ClientBuffer, Response);
        if (NT_SUCCESS(Status))
        {
            *ReturnBuffer = ClientBuffer;
            *ReturnLength = Offset;
        }
        else
            LsaFunctions->FreeClientBuffer(KerbCall.Request, ClientBuffer);
    }
    free(Response);
    return Status;
}

static NTSTATUS
KerbSspAcquire(KERB_SSP_CALL *Call)
{
    const KERB_SSP_REQUEST *Request = Call->Request;
    UNICODE_STRING User, Domain, Password;
    LSA_SEC_HANDLE Credential = 0;
    TimeStamp Expiry = { 0 };
    PVOID AuthData = NULL;
    NTSTATUS Status;

    if (!KerbGetString(Call, &Request->Target, &Call->Target) ||
        !KerbGetString(Call, &Request->User, &User) ||
        !KerbGetString(Call, &Request->Domain, &Domain) ||
        !KerbGetString(Call, &Request->Password, &Password))
        return SEC_E_INVALID_TOKEN;

    if (Request->HaveIdentity)
    {
        Call->Identity.User = User.Buffer;
        Call->Identity.UserLength = User.Length / sizeof(WCHAR);
        Call->Identity.Domain = Domain.Buffer;
        Call->Identity.DomainLength = Domain.Length / sizeof(WCHAR);
        Call->Identity.Password = Password.Buffer;
        Call->Identity.PasswordLength = Password.Length / sizeof(WCHAR);
        Call->Identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
        AuthData = &Call->Identity;

        /* The realm of these credentials is the one to assume for names
         * without a realm while they are used */
        if (Domain.Length && Domain.Length < sizeof(KerbCall.RealmHint))
        {
            memcpy(KerbCall.RealmHint, Domain.Buffer, Domain.Length);
            KerbCall.RealmHint[Domain.Length / sizeof(WCHAR)] = 0;
            CharUpperW(KerbCall.RealmHint);
        }
    }

    Status = KerbTable->SpAcquireCredentialsHandle(Call->Target.Length ? &Call->Target : NULL,
                                                   Request->Flags, &KerbCall.LogonId, AuthData,
                                                   NULL, NULL, &Credential, &Expiry);
    if (Status == SEC_E_NO_CREDENTIALS && !Request->HaveIdentity && !Call->Target.Length &&
        (Request->Flags & SECPKG_CRED_OUTBOUND))
    {
        KERB_HANDLE *Entry;

        /* As on Windows, the logon session's credentials can be acquired
         * before it has a TGT: they are looked for when first used */
        if (!(Entry = calloc(1, sizeof(*Entry))))
            return SEC_E_INSUFFICIENT_MEMORY;
        Entry->Handle = (LSA_SEC_HANDLE)Entry;
        Entry->ProcessId = KerbCall.ProcessId;
        Entry->Deferred = TRUE;
        Entry->CredentialUse = Request->Flags;
        list_add_tail(&KerbHandles, &Entry->Entry);
        Call->Response.Credential = Entry->Handle;
        Call->Response.Expiry = MAXLONGLONG;
        return SEC_E_OK;
    }
    if (Status == SEC_E_OK)
    {
        if (!KerbAddHandle(Credential, FALSE, KerbCall.RealmHint))
        {
            KerbTable->FreeCredentialsHandle(Credential);
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        Call->Response.Credential = Credential;
        Call->Response.Expiry = ((LONGLONG)Expiry.HighPart << 32) | Expiry.LowPart;
    }
    return Status;
}

/* The default credentials of a deferred handle */
static NTSTATUS
KerbResolveCredential(KERB_HANDLE *Credential)
{
    TimeStamp Expiry;
    NTSTATUS Status;

    if (!Credential->Deferred)
        return SEC_E_OK;
    Status = KerbTable->SpAcquireCredentialsHandle(NULL, Credential->CredentialUse, &KerbCall.LogonId, NULL,
                                                   NULL, NULL, &Credential->Package, &Expiry);
    if (Status == SEC_E_OK)
        Credential->Deferred = FALSE;
    return Status;
}

static NTSTATUS
KerbSspFree(KERB_SSP_CALL *Call)
{
    KERB_HANDLE *Handle = KerbFindHandle(Call->Request->Credential, FALSE);
    NTSTATUS Status;

    if (!Handle)
        return SEC_E_INVALID_HANDLE;
    Status = Handle->Deferred ? SEC_E_OK : KerbTable->FreeCredentialsHandle(Handle->Package);
    KerbRemoveHandle(Handle);
    return Status;
}

static NTSTATUS
KerbSspContext(KERB_SSP_CALL *Call, BOOL Accept)
{
    const KERB_SSP_REQUEST *Request = Call->Request;
    KERB_HANDLE *Credential = NULL, *Context = NULL;
    LSA_SEC_HANDLE NewContext = 0;
    SecBuffer OutBuffer, ContextData = { 0, 0, NULL };
    SecBufferDesc OutDesc;
    BOOLEAN Mapped = FALSE;
    TimeStamp Expiry = { 0 };
    ULONG Attributes = 0, ContextReq = Request->Flags & ~ISC_REQ_ALLOCATE_MEMORY;
    NTSTATUS Status;

    if (Request->Credential && !(Credential = KerbFindHandle(Request->Credential, FALSE)))
        return SEC_E_INVALID_HANDLE;
    if (Request->Context && !(Context = KerbFindHandle(Request->Context, TRUE)))
        return SEC_E_INVALID_HANDLE;
    if (!KerbGetString(Call, &Request->Target, &Call->Target))
        return SEC_E_INVALID_TOKEN;
    if (Credential && (Status = KerbResolveCredential(Credential)) != SEC_E_OK)
        return Status;
    if ((Status = KerbGetBuffers(Call)) != SEC_E_OK)
        return Status;
    if (Credential && Credential->Realm[0])
        lstrcpynW(KerbCall.RealmHint, Credential->Realm, ARRAYSIZE(KerbCall.RealmHint));
    else if (Context && Context->Realm[0])
        lstrcpynW(KerbCall.RealmHint, Context->Realm, ARRAYSIZE(KerbCall.RealmHint));

    OutBuffer.BufferType = SECBUFFER_TOKEN;
    OutBuffer.cbBuffer = KERBEROS_MAX_BUF;
    if (!(OutBuffer.pvBuffer = malloc(KERBEROS_MAX_BUF)))
        return SEC_E_INSUFFICIENT_MEMORY;
    OutDesc.ulVersion = SECBUFFER_VERSION;
    OutDesc.cBuffers = 1;
    OutDesc.pBuffers = &OutBuffer;

    if (Accept)
        Status = KerbTable->AcceptLsaModeContext(Credential ? Credential->Package : 0,
                                                 Context ? Context->Handle : 0,
                                                 Call->InDesc.cBuffers ? &Call->InDesc : NULL,
                                                 ContextReq, SECURITY_NATIVE_DREP, &NewContext,
                                                 &OutDesc, &Attributes, &Expiry, &Mapped, &ContextData);
    else
        Status = KerbTable->InitLsaModeContext(Credential ? Credential->Package : 0,
                                               Context ? Context->Handle : 0,
                                               Call->Target.Length ? &Call->Target : NULL,
                                               ContextReq, SECURITY_NATIVE_DREP,
                                               Call->InDesc.cBuffers ? &Call->InDesc : NULL,
                                               &NewContext, &OutDesc, &Attributes, &Expiry,
                                               &Mapped, &ContextData);

    if (Status == SEC_E_OK && Mapped)
    {
        /* The user-mode half lives in lsass too */
        Status = KerbUserTable->InitUserModeContext(NewContext, &ContextData);
        LsaFunctions->FreeLsaHeap(ContextData.pvBuffer);
    }

    if (Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED)
    {
        if (NewContext && (!Context || NewContext != Context->Handle))
        {
            if (!KerbAddHandle(NewContext, TRUE, KerbCall.RealmHint))
                Status = SEC_E_INSUFFICIENT_MEMORY;
        }
        Call->Response.Context = NewContext;
        Call->Response.ContextAttributes = Attributes;
        Call->Response.Expiry = ((LONGLONG)Expiry.HighPart << 32) | Expiry.LowPart;
        Call->OutBuffers = &OutBuffer;
        Call->OutCount = 1;
    }
    Call->Response.Status = Status;
    return Status;
}

static NTSTATUS
KerbSspDelete(KERB_SSP_CALL *Call)
{
    KERB_HANDLE *Handle = KerbFindHandle(Call->Request->Context, TRUE);
    NTSTATUS Status;

    if (!Handle)
        return SEC_E_INVALID_HANDLE;
    KerbUserTable->DeleteUserModeContext(Handle->Handle);
    Status = KerbTable->DeleteContext(Handle->Handle);
    KerbRemoveHandle(Handle);
    return Status;
}

static NTSTATUS
KerbSspQuery(KERB_SSP_CALL *Call)
{
    KERB_HANDLE *Handle = KerbFindHandle(Call->Request->Context, TRUE);
    union
    {
        SecPkgContext_Sizes Sizes;
        SecPkgContext_SessionKey SessionKey;
        SecPkgContext_NamesW Names;
    } Info;
    NTSTATUS Status;

    if (!Handle)
        return SEC_E_INVALID_HANDLE;

    RtlZeroMemory(&Info, sizeof(Info));
    switch (Call->Request->Attribute)
    {
    case SECPKG_ATTR_SIZES:
    case SECPKG_ATTR_SESSION_KEY:
    case SECPKG_ATTR_NAMES:
        break;
    default:
        return SEC_E_UNSUPPORTED_FUNCTION;
    }

    Status = KerbTable->SpQueryContextAttributes(Handle->Handle, Call->Request->Attribute, &Info);
    if (Status != SEC_E_OK)
        return Status;

    switch (Call->Request->Attribute)
    {
    case SECPKG_ATTR_SIZES:
        if ((Call->Data = malloc(sizeof(Info.Sizes))))
        {
            memcpy(Call->Data, &Info.Sizes, sizeof(Info.Sizes));
            Call->DataLength = sizeof(Info.Sizes);
        }
        break;
    case SECPKG_ATTR_SESSION_KEY:
        if ((Call->Data = malloc(max(Info.SessionKey.SessionKeyLength, 1))))
        {
            memcpy(Call->Data, Info.SessionKey.SessionKey, Info.SessionKey.SessionKeyLength);
            Call->DataLength = Info.SessionKey.SessionKeyLength;
        }
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info.SessionKey.SessionKey);
        break;
    case SECPKG_ATTR_NAMES:
        Call->DataLength = (wcslen(Info.Names.sUserName) + 1) * sizeof(WCHAR);
        if ((Call->Data = malloc(Call->DataLength)))
            memcpy(Call->Data, Info.Names.sUserName, Call->DataLength);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info.Names.sUserName);
        break;
    }
    return Call->Data ? SEC_E_OK : SEC_E_INSUFFICIENT_MEMORY;
}

static NTSTATUS
KerbSspMessage(KERB_SSP_CALL *Call)
{
    const KERB_SSP_REQUEST *Request = Call->Request;
    KERB_HANDLE *Handle = KerbFindHandle(Request->Context, TRUE);
    ULONG Qop = Request->Flags;
    NTSTATUS Status;

    if (!Handle)
        return SEC_E_INVALID_HANDLE;
    if ((Status = KerbGetBuffers(Call)) != SEC_E_OK)
        return Status;

    switch (Request->MessageType)
    {
    case KerbSspMakeSignature:
        Status = KerbUserTable->MakeSignature(Handle->Handle, Qop, &Call->InDesc, Request->SequenceNumber);
        break;
    case KerbSspVerifySignature:
        Status = KerbUserTable->VerifySignature(Handle->Handle, &Call->InDesc, Request->SequenceNumber, &Qop);
        break;
    case KerbSspSealMessage:
        Status = KerbUserTable->SealMessage(Handle->Handle, Qop, &Call->InDesc, Request->SequenceNumber);
        break;
    default:
        Status = KerbUserTable->UnsealMessage(Handle->Handle, &Call->InDesc, Request->SequenceNumber, &Qop);
        break;
    }
    if (Status == SEC_E_OK)
    {
        Call->Response.Qop = Qop;
        Call->OutBuffers = Call->InBuffers;
        Call->OutCount = Call->InDesc.cBuffers;
    }
    return Status;
}

static NTSTATUS
KerbCallSsp(PVOID SubmitBuffer, ULONG SubmitLength, PVOID *ReturnBuffer, PULONG ReturnLength,
            PNTSTATUS ProtocolStatus)
{
    KERB_SSP_CALL Call;
    KERB_SSP_MESSAGE_TYPE Type;
    PVOID FreeOut = NULL;
    NTSTATUS Status;

    if (SubmitLength < sizeof(KERB_SSP_REQUEST) || SubmitLength > KERB_SSP_MAX_MESSAGE)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Call, sizeof(Call));
    Call.Request = SubmitBuffer;
    Call.RequestLength = SubmitLength;
    Type = Call.Request->MessageType;

    KerbCall.Local = TRUE;
    switch (Type)
    {
    case KerbSspAcquireCredentials:
        Status = KerbSspAcquire(&Call);
        break;
    case KerbSspFreeCredentials:
        Status = KerbSspFree(&Call);
        break;
    case KerbSspInitializeContext:
    case KerbSspAcceptContext:
        Status = KerbSspContext(&Call, Type == KerbSspAcceptContext);
        if (Call.OutCount)
            FreeOut = Call.OutBuffers[0].pvBuffer;
        break;
    case KerbSspDeleteContext:
        Status = KerbSspDelete(&Call);
        break;
    case KerbSspQueryContextAttributes:
        Status = KerbSspQuery(&Call);
        break;
    case KerbSspMakeSignature:
    case KerbSspVerifySignature:
    case KerbSspSealMessage:
    case KerbSspUnsealMessage:
        Status = KerbSspMessage(&Call);
        break;
    default:
        Status = SEC_E_UNSUPPORTED_FUNCTION;
        break;
    }
    KerbCall.Local = FALSE;

    Call.Response.Status = Status;
    *ProtocolStatus = Status;
    Status = KerbSendResponse(&Call, ReturnBuffer, ReturnLength);

    KerbFreeBuffers(&Call);
    free(FreeOut);
    free(Call.Data);
    return Status;
}

/* lsasrv entry points ****************************************************/

NTSTATUS NTAPI
LsaApInitializePackage(ULONG AuthenticationPackageId, PLSA_DISPATCH_TABLE LsaDispatchTable,
                       PLSA_STRING Database, PLSA_STRING Confidentiality, PLSA_STRING *AuthenticationPackageName)
{
    SECPKG_PARAMETERS Parameters;
    ULONG Version, Count;
    NTSTATUS Status;

    LsaFunctions = (PLSA_SECPKG_FUNCTION_TABLE)LsaDispatchTable;

    KerbLocalLsaFunctions = *LsaFunctions;
    KerbLocalLsaFunctions.AllocateLsaHeap = KerbAllocateLsaHeap;
    KerbLocalLsaFunctions.FreeLsaHeap = KerbFreeLsaHeap;
    KerbLocalLsaFunctions.AllocateClientBuffer = KerbAllocateClientBuffer;
    KerbLocalLsaFunctions.FreeClientBuffer = KerbFreeClientBuffer;
    KerbLocalLsaFunctions.CopyToClientBuffer = KerbCopyToClientBuffer;
    KerbLocalLsaFunctions.CopyFromClientBuffer = KerbCopyFromClientBuffer;
    KerbLocalLsaFunctions.MapBuffer = KerbMapBuffer;
    KerbLocalLsaFunctions.GetCallInfo = KerbGetCallInfo;

    if (!krb5int_reactos_default_profile &&
        profile_init_vtable(&KerbProfileVtable, NULL, &krb5int_reactos_default_profile))
        return STATUS_INTERNAL_ERROR;

    Status = SpLsaModeInitialize(SECPKG_INTERFACE_VERSION, &Version, &KerbTable, &Count);
    if (NT_SUCCESS(Status))
        Status = SpUserModeInitialize(SECPKG_INTERFACE_VERSION, &Version, &KerbUserTable, &Count);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(&Parameters, sizeof(Parameters));
    Status = KerbTable->Initialize(AuthenticationPackageId, &Parameters, &KerbLocalLsaFunctions);
    if (!NT_SUCCESS(Status))
        return Status;

    return KerbTable->InitializePackage(AuthenticationPackageId, LsaDispatchTable, Database,
                                        Confidentiality, AuthenticationPackageName);
}

static NTSTATUS
KerbPurgeTicketCache(PVOID SubmitBuffer, ULONG SubmitLength, PNTSTATUS ProtocolStatus)
{
    PKERB_PURGE_TKT_CACHE_REQUEST Request = SubmitBuffer;

    if (SubmitLength < sizeof(*Request))
        return STATUS_INVALID_PARAMETER;
    if (Request->LogonId.LowPart || Request->LogonId.HighPart)
        return STATUS_ACCESS_DENIED;

    /* FIXME: purge only the tickets of the given server */
    if (!Request->ServerName.Length && !Request->RealmName.Length)
        KerbDestroyLogonCache(&KerbCall.LogonId);
    *ProtocolStatus = STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

static NTSTATUS
KerbCallPackage(PLSA_CLIENT_REQUEST ClientRequest, PVOID SubmitBuffer, PVOID ClientBufferBase,
                ULONG SubmitBufferLength, PVOID *ProtocolReturnBuffer, PULONG ReturnBufferLength,
                PNTSTATUS ProtocolStatus)
{
    ULONG MessageType;
    NTSTATUS Status;

    *ProtocolReturnBuffer = NULL;
    *ReturnBufferLength = 0;
    *ProtocolStatus = STATUS_SUCCESS;

    if (!SubmitBuffer || SubmitBufferLength < sizeof(ULONG))
        return STATUS_INVALID_PARAMETER;
    MessageType = *(PULONG)SubmitBuffer;

    Status = KerbBeginCall(ClientRequest);
    if (!NT_SUCCESS(Status))
        return Status;

    if (MessageType > KERB_SSP_MESSAGE_BASE && MessageType <= KerbSspUnsealMessage)
    {
        Status = KerbCallSsp(SubmitBuffer, SubmitBufferLength, ProtocolReturnBuffer,
                             ReturnBufferLength, ProtocolStatus);
    }
    else if (MessageType == KerbPurgeTicketCacheMessage)
    {
        Status = KerbPurgeTicketCache(SubmitBuffer, SubmitBufferLength, ProtocolStatus);
    }
    else
    {
        Status = KerbTable->CallPackageUntrusted(ClientRequest, SubmitBuffer, ClientBufferBase,
                                                 SubmitBufferLength, ProtocolReturnBuffer,
                                                 ReturnBufferLength, ProtocolStatus);
    }

    KerbEndCall();
    return Status;
}

NTSTATUS NTAPI
LsaApCallPackage(PLSA_CLIENT_REQUEST ClientRequest, PVOID ProtocolSubmitBuffer, PVOID ClientBufferBase,
                 ULONG SubmitBufferLength, PVOID *ProtocolReturnBuffer, PULONG ReturnBufferLength,
                 PNTSTATUS ProtocolStatus)
{
    return KerbCallPackage(ClientRequest, ProtocolSubmitBuffer, ClientBufferBase, SubmitBufferLength,
                           ProtocolReturnBuffer, ReturnBufferLength, ProtocolStatus);
}

NTSTATUS NTAPI
LsaApCallPackageUntrusted(PLSA_CLIENT_REQUEST ClientRequest, PVOID ProtocolSubmitBuffer, PVOID ClientBufferBase,
                          ULONG SubmitBufferLength, PVOID *ProtocolReturnBuffer, PULONG ReturnBufferLength,
                          PNTSTATUS ProtocolStatus)
{
    return KerbCallPackage(ClientRequest, ProtocolSubmitBuffer, ClientBufferBase, SubmitBufferLength,
                           ProtocolReturnBuffer, ReturnBufferLength, ProtocolStatus);
}

NTSTATUS NTAPI
LsaApCallPackagePassthrough(PLSA_CLIENT_REQUEST ClientRequest, PVOID ProtocolSubmitBuffer,
                            PVOID ClientBufferBase, ULONG SubmitBufferLength, PVOID *ProtocolReturnBuffer,
                            PULONG ReturnBufferLength, PNTSTATUS ProtocolStatus)
{
    return STATUS_NOT_IMPLEMENTED;
}

VOID NTAPI
LsaApLogonTerminated(PLUID LogonId)
{
    EnterCriticalSection(&KerbLock);
    KerbDestroyLogonCache(LogonId);
    LeaveCriticalSection(&KerbLock);
}

NTSTATUS NTAPI
LsaApLogonUserEx2(PLSA_CLIENT_REQUEST ClientRequest, SECURITY_LOGON_TYPE LogonType,
                  PVOID ProtocolSubmitBuffer, PVOID ClientBufferBase, ULONG SubmitBufferSize,
                  PVOID *ProfileBuffer, PULONG ProfileBufferSize, PLUID LogonId, PNTSTATUS SubStatus,
                  PLSA_TOKEN_INFORMATION_TYPE TokenInformationType, PVOID *TokenInformation,
                  PUNICODE_STRING *AccountName, PUNICODE_STRING *AuthenticatingAuthority,
                  PUNICODE_STRING *MachineName, PSECPKG_PRIMARY_CRED PrimaryCredentials,
                  PSECPKG_SUPPLEMENTAL_CRED_ARRAY *SupplementalCredentials)
{
    /* FIXME: domain logons (KerbInteractiveLogon) need a PAC to build a token from */
    FIXME("logon type %d not supported\n", LogonType);
    return STATUS_NOT_IMPLEMENTED;
}

BOOL WINAPI
DllMain(HINSTANCE hInstance, DWORD Reason, LPVOID Reserved)
{
    switch (Reason)
    {
    case DLL_PROCESS_ATTACH:
        InitializeCriticalSection(&KerbLock);
        krb5int_thread_support_init__auxinit();
        com_err_initialize__auxinit();
        profile_library_initializer__auxinit();
        krb5int_lib_init__auxinit();
        gssint_mechglue_init__auxinit();
        break;

    case DLL_THREAD_DETACH:
        krb5int_thread_detach_hook();
        break;
    }
    return TRUE;
}
