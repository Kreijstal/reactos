/*
 * Copyright 2005, 2006 Kai Blin
 * Copyright 2016 Jacek Caban for CodeWeavers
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

#include "precomp.h"

#include <assert.h>
#include <ntsecapi.h>
#include <kerbssp.h>

#include <wine/debug.h>
WINE_DEFAULT_DEBUG_CHANNEL(secur32);

/*
 * The package itself (kerberos.dll) runs in lsass; every call is marshalled
 * into a KERB_SSP_* message for LsaCallAuthenticationPackage. Handles given
 * to the caller point to a small local record of the lsass handle, so a
 * 32-bit process works with a 64-bit lsass.
 */

#define KERBEROS_MAX_BUF 48000

struct kerb_handle
{
    ULONGLONG lsa_handle;
};

static HANDLE kerb_lsa_handle;
static ULONG kerb_package_id;
static SECURITY_STATUS kerb_connect_status = SEC_E_INTERNAL_ERROR;
static BOOL kerb_connected;

/* not InitOnceExecuteOnce: secur32 also runs on NT 5.2 */
static CRITICAL_SECTION kerb_connect_cs;
static CRITICAL_SECTION_DEBUG kerb_connect_cs_debug =
{
    0, 0, &kerb_connect_cs,
    { &kerb_connect_cs_debug.ProcessLocksList, &kerb_connect_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": kerb_connect_cs") }
};
static CRITICAL_SECTION kerb_connect_cs = { &kerb_connect_cs_debug, -1, 0, 0, 0, 0 };

static const SecPkgInfoW infoW;
static const SecPkgInfoA infoA;

static void kerb_connect( void )
{
    LSA_STRING name;
    NTSTATUS status;

    EnterCriticalSection( &kerb_connect_cs );
    if (kerb_connected)
    {
        LeaveCriticalSection( &kerb_connect_cs );
        return;
    }
    RtlInitString( (PSTRING)&name, MICROSOFT_KERBEROS_NAME_A );
    status = LsaConnectUntrusted( &kerb_lsa_handle );
    if (NT_SUCCESS(status))
    {
        status = LsaLookupAuthenticationPackage( kerb_lsa_handle, &name, &kerb_package_id );
        if (!NT_SUCCESS(status))
        {
            LsaDeregisterLogonProcess( kerb_lsa_handle );
            kerb_lsa_handle = NULL;
        }
    }
    if (NT_SUCCESS(status))
        kerb_connect_status = SEC_E_OK;
    else
    {
        WARN( "no Kerberos package in lsass: %08lx\n", status );
        kerb_connect_status = SEC_E_SECPKG_NOT_FOUND;
    }
    kerb_connected = TRUE;
    LeaveCriticalSection( &kerb_connect_cs );
}

/* Builds requests; strings and buffers follow the fixed part */
struct kerb_request
{
    KERB_SSP_REQUEST *req;
    ULONG size, used;
};

static BOOL kerb_request_init( struct kerb_request *r, ULONG type, ULONG extra )
{
    r->size = sizeof(KERB_SSP_REQUEST) + extra;
    if (r->size > KERB_SSP_MAX_MESSAGE) return FALSE;
    if (!(r->req = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, r->size ))) return FALSE;
    r->used = sizeof(KERB_SSP_REQUEST);
    r->req->MessageType = type;
    return TRUE;
}

static ULONG kerb_request_put( struct kerb_request *r, const void *data, ULONG len )
{
    ULONG offset = r->used;
    assert( r->used + len <= r->size );
    if (len) memcpy( (BYTE *)r->req + offset, data, len );
    r->used += len;
    return offset;
}

static void kerb_request_string( struct kerb_request *r, KERB_SSP_STRING *str, const WCHAR *data, ULONG chars )
{
    str->Length = chars * sizeof(WCHAR);
    str->Offset = kerb_request_put( r, data, str->Length );
}

static ULONG buffers_size( const SecBufferDesc *desc )
{
    ULONG i, size = 0;
    if (!desc) return 0;
    for (i = 0; i < desc->cBuffers; i++) size += desc->pBuffers[i].cbBuffer;
    return size;
}

static SECURITY_STATUS kerb_request_buffers( struct kerb_request *r, const SecBufferDesc *desc )
{
    ULONG i;
    if (!desc) return SEC_E_OK;
    if (desc->cBuffers > KERB_SSP_MAX_BUFFERS) return SEC_E_INVALID_TOKEN;
    for (i = 0; i < desc->cBuffers; i++)
    {
        const SecBuffer *buf = &desc->pBuffers[i];
        if (buf->cbBuffer && !buf->pvBuffer) return SEC_E_INVALID_TOKEN;
        r->req->Buffers[i].BufferType = buf->BufferType;
        r->req->Buffers[i].Length = buf->cbBuffer;
        r->req->Buffers[i].Offset = kerb_request_put( r, buf->pvBuffer, buf->cbBuffer );
    }
    r->req->BufferCount = desc->cBuffers;
    return SEC_E_OK;
}

/* Sends the request; on success *reply must be freed with LsaFreeReturnBuffer */
static SECURITY_STATUS kerb_call( struct kerb_request *r, KERB_SSP_RESPONSE **reply, ULONG *reply_len )
{
    NTSTATUS status, protocol_status;
    void *ret = NULL;
    ULONG len = 0;

    *reply = NULL;
    kerb_connect();
    if (kerb_connect_status != SEC_E_OK)
    {
        SecureZeroMemory( r->req, r->used );
        HeapFree( GetProcessHeap(), 0, r->req );
        return kerb_connect_status;
    }

    status = LsaCallAuthenticationPackage( kerb_lsa_handle, kerb_package_id, r->req, r->used,
                                           &ret, &len, &protocol_status );
    SecureZeroMemory( r->req, r->used ); /* may hold a password */
    HeapFree( GetProcessHeap(), 0, r->req );
    r->req = NULL;
    if (!NT_SUCCESS(status))
    {
        WARN( "LsaCallAuthenticationPackage failed: %08lx\n", status );
        if (ret) LsaFreeReturnBuffer( ret );
        return status == STATUS_NO_MEMORY ? SEC_E_INSUFFICIENT_MEMORY : SEC_E_INTERNAL_ERROR;
    }
    if (!ret || len < sizeof(KERB_SSP_RESPONSE))
    {
        if (ret) LsaFreeReturnBuffer( ret );
        return protocol_status ? protocol_status : SEC_E_INTERNAL_ERROR;
    }
    *reply = ret;
    *reply_len = len;
    return ((KERB_SSP_RESPONSE *)ret)->Status;
}

static const BYTE *reply_bytes( const KERB_SSP_RESPONSE *reply, ULONG reply_len, ULONG offset, ULONG len )
{
    if (offset > reply_len || len > reply_len - offset) return NULL;
    return (const BYTE *)reply + offset;
}

static void set_expiry( TimeStamp *expiry, LONGLONG value )
{
    if (!expiry) return;
    expiry->LowPart = (ULONG)value;
    expiry->HighPart = (LONG)(value >> 32);
}

static struct kerb_handle *get_handle( const SecHandle *handle )
{
    if (!handle || !handle->dwLower) return NULL;
    return (struct kerb_handle *)handle->dwLower;
}

static WCHAR *strdupAtoW( const char *str, ULONG len, UINT cp )
{
    WCHAR *ret;
    int count;
    if (!str) return NULL;
    count = MultiByteToWideChar( cp, 0, str, len, NULL, 0 );
    if (!(ret = HeapAlloc( GetProcessHeap(), 0, (count + 1) * sizeof(WCHAR) ))) return NULL;
    MultiByteToWideChar( cp, 0, str, len, ret, count );
    ret[count] = 0;
    return ret;
}

/***********************************************************************
 *              QueryCredentialsAttributesA
 */
static SECURITY_STATUS SEC_ENTRY kerberos_QueryCredentialsAttributesA(CredHandle *phCredential, ULONG ulAttribute, void *pBuffer)
{
    FIXME("(%p %lu %p)\n", phCredential, ulAttribute, pBuffer);
    return SEC_E_UNSUPPORTED_FUNCTION;
}

/***********************************************************************
 *              QueryCredentialsAttributesW
 */
static SECURITY_STATUS SEC_ENTRY kerberos_QueryCredentialsAttributesW(CredHandle *phCredential, ULONG ulAttribute, void *pBuffer)
{
    FIXME("(%p, %lu, %p)\n", phCredential, ulAttribute, pBuffer);
    return SEC_E_UNSUPPORTED_FUNCTION;
}

static SECURITY_STATUS acquire_credentials( const WCHAR *principal, ULONG use, const WCHAR *user, ULONG user_len,
                                            const WCHAR *domain, ULONG domain_len, const WCHAR *password,
                                            ULONG password_len, BOOL have_identity, CredHandle *phCredential,
                                            TimeStamp *ptsExpiry )
{
    struct kerb_request r;
    KERB_SSP_RESPONSE *reply;
    struct kerb_handle *handle;
    ULONG principal_len = principal ? lstrlenW( principal ) : 0, reply_len;
    SECURITY_STATUS status;

    if (!phCredential) return SEC_E_INVALID_HANDLE;
    if (!kerb_request_init( &r, KerbSspAcquireCredentials,
                            (principal_len + user_len + domain_len + password_len) * sizeof(WCHAR) ))
        return SEC_E_INSUFFICIENT_MEMORY;
    r.req->Flags = use;
    r.req->HaveIdentity = have_identity;
    kerb_request_string( &r, &r.req->Target, principal, principal_len );
    kerb_request_string( &r, &r.req->User, user, user_len );
    kerb_request_string( &r, &r.req->Domain, domain, domain_len );
    kerb_request_string( &r, &r.req->Password, password, password_len );

    status = kerb_call( &r, &reply, &reply_len );
    if (status == SEC_E_OK)
    {
        if (!(handle = HeapAlloc( GetProcessHeap(), 0, sizeof(*handle) )))
        {
            /* FIXME: the lsass credential leaks until the process exits */
            status = SEC_E_INSUFFICIENT_MEMORY;
        }
        else
        {
            handle->lsa_handle = reply->Credential;
            phCredential->dwLower = (ULONG_PTR)handle;
            phCredential->dwUpper = 0;
            set_expiry( ptsExpiry, reply->Expiry );
        }
    }
    if (reply) LsaFreeReturnBuffer( reply );
    return status;
}

/***********************************************************************
 *              AcquireCredentialsHandleW
 */
static SECURITY_STATUS SEC_ENTRY kerberos_AcquireCredentialsHandleW(SEC_WCHAR *pszPrincipal, SEC_WCHAR *pszPackage, ULONG fCredentialUse,
        LUID *pLogonID, void *pAuthData, SEC_GET_KEY_FN pGetKeyFn, void *pGetKeyArgument, CredHandle *phCredential, TimeStamp *ptsExpiry)
{
    const WCHAR *user = NULL, *domain = NULL, *password = NULL;
    WCHAR *userW = NULL, *domainW = NULL, *passwordW = NULL;
    ULONG user_len = 0, domain_len = 0, password_len = 0, flags = 0;
    SECURITY_STATUS status;

    TRACE("(%s %s 0x%08lx %p %p %p %p %p %p)\n", debugstr_w(pszPrincipal), debugstr_w(pszPackage), fCredentialUse,
          pLogonID, pAuthData, pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry);

    if (pLogonID && (pLogonID->LowPart || pLogonID->HighPart))
        FIXME("explicit logon id not supported\n");

    if (pAuthData)
    {
        const SEC_WINNT_AUTH_IDENTITY_EXW *ex = pAuthData;
        const void *u, *d, *p;

        if (ex->Version == SEC_WINNT_AUTH_IDENTITY_VERSION)
        {
            u = ex->User; d = ex->Domain; p = ex->Password;
            user_len = ex->UserLength; domain_len = ex->DomainLength; password_len = ex->PasswordLength;
            flags = ex->Flags;
        }
        else
        {
            const SEC_WINNT_AUTH_IDENTITY_W *id = pAuthData;
            u = id->User; d = id->Domain; p = id->Password;
            user_len = id->UserLength; domain_len = id->DomainLength; password_len = id->PasswordLength;
            flags = id->Flags;
        }
        if (flags & SEC_WINNT_AUTH_IDENTITY_ANSI)
        {
            userW = strdupAtoW( u, user_len, CP_ACP );
            domainW = strdupAtoW( d, domain_len, CP_ACP );
            passwordW = strdupAtoW( p, password_len, CP_ACP );
            user = userW; domain = domainW; password = passwordW;
            user_len = user ? lstrlenW( user ) : 0;
            domain_len = domain ? lstrlenW( domain ) : 0;
            password_len = password ? lstrlenW( password ) : 0;
        }
        else
        {
            user = u; domain = d; password = p;
        }
        if (!user) user_len = 0;
        if (!domain) domain_len = 0;
        if (!password) password_len = 0;
    }

    status = acquire_credentials( pszPrincipal, fCredentialUse, user, user_len, domain, domain_len,
                                  password, password_len, pAuthData != NULL, phCredential, ptsExpiry );

    HeapFree( GetProcessHeap(), 0, userW );
    HeapFree( GetProcessHeap(), 0, domainW );
    if (passwordW)
    {
        SecureZeroMemory( passwordW, password_len * sizeof(WCHAR) );
        HeapFree( GetProcessHeap(), 0, passwordW );
    }
    return status;
}

/***********************************************************************
 *              AcquireCredentialsHandleA
 */
static SECURITY_STATUS SEC_ENTRY kerberos_AcquireCredentialsHandleA(SEC_CHAR *pszPrincipal, SEC_CHAR *pszPackage, ULONG fCredentialUse,
        LUID *pLogonID, void *pAuthData, SEC_GET_KEY_FN pGetKeyFn, void *pGetKeyArgument, CredHandle *phCredential, TimeStamp *ptsExpiry)
{
    SEC_WINNT_AUTH_IDENTITY_W identity, *pidentity = NULL;
    WCHAR *principal = NULL, *user = NULL, *domain = NULL, *password = NULL;
    SECURITY_STATUS status;

    TRACE("(%s %s 0x%08lx %p %p %p %p %p %p)\n", debugstr_a(pszPrincipal), debugstr_a(pszPackage), fCredentialUse,
          pLogonID, pAuthData, pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry);

    if (pszPrincipal && !(principal = strdupAtoW( pszPrincipal, -1, CP_ACP ))) return SEC_E_INSUFFICIENT_MEMORY;
    if (pAuthData)
    {
        const SEC_WINNT_AUTH_IDENTITY_EXA *ex = pAuthData;
        const SEC_WINNT_AUTH_IDENTITY_A *id = pAuthData;
        const unsigned char *u, *d, *p;
        ULONG ul, dl, pl, flags;
        UINT cp;

        if (ex->Version == SEC_WINNT_AUTH_IDENTITY_VERSION)
        {
            u = ex->User; d = ex->Domain; p = ex->Password;
            ul = ex->UserLength; dl = ex->DomainLength; pl = ex->PasswordLength; flags = ex->Flags;
        }
        else
        {
            u = id->User; d = id->Domain; p = id->Password;
            ul = id->UserLength; dl = id->DomainLength; pl = id->PasswordLength; flags = id->Flags;
        }
        if (flags & SEC_WINNT_AUTH_IDENTITY_UNICODE)
        {
            HeapFree( GetProcessHeap(), 0, principal );
            return kerberos_AcquireCredentialsHandleW( NULL, NULL, fCredentialUse, pLogonID, pAuthData,
                                                       pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry );
        }
        cp = CP_ACP;
        user = strdupAtoW( (const char *)u, ul, cp );
        domain = strdupAtoW( (const char *)d, dl, cp );
        password = strdupAtoW( (const char *)p, pl, cp );
        identity.User = user;
        identity.UserLength = user ? lstrlenW( user ) : 0;
        identity.Domain = domain;
        identity.DomainLength = domain ? lstrlenW( domain ) : 0;
        identity.Password = password;
        identity.PasswordLength = password ? lstrlenW( password ) : 0;
        identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
        pidentity = &identity;
    }

    status = kerberos_AcquireCredentialsHandleW( principal, NULL, fCredentialUse, pLogonID, pidentity,
                                                 pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry );
    HeapFree( GetProcessHeap(), 0, principal );
    HeapFree( GetProcessHeap(), 0, user );
    HeapFree( GetProcessHeap(), 0, domain );
    if (password)
    {
        SecureZeroMemory( password, lstrlenW( password ) * sizeof(WCHAR) );
        HeapFree( GetProcessHeap(), 0, password );
    }
    return status;
}

static SecBuffer *find_token( SecBufferDesc *desc )
{
    ULONG i;
    if (!desc) return NULL;
    for (i = 0; i < desc->cBuffers; i++)
        if ((desc->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_TOKEN) return &desc->pBuffers[i];
    return NULL;
}

static SECURITY_STATUS context_call( BOOL accept, CredHandle *phCredential, CtxtHandle *phContext,
                                     const WCHAR *target, ULONG fContextReq, SecBufferDesc *pInput,
                                     CtxtHandle *phNewContext, SecBufferDesc *pOutput,
                                     ULONG *pfContextAttr, TimeStamp *ptsExpiry )
{
    struct kerb_handle *cred = get_handle( phCredential ), *ctx = get_handle( phContext ), *new_ctx = NULL;
    ULONG target_len = target ? lstrlenW( target ) : 0, reply_len;
    struct kerb_request r;
    KERB_SSP_RESPONSE *reply = NULL;
    SecBuffer *out;
    SECURITY_STATUS status;

    if (!cred && !ctx) return SEC_E_INVALID_HANDLE;
    if (!phNewContext) return SEC_E_INVALID_HANDLE;
    if (!(out = find_token( pOutput ))) return SEC_E_BUFFER_TOO_SMALL;

    if (!kerb_request_init( &r, accept ? KerbSspAcceptContext : KerbSspInitializeContext,
                            target_len * sizeof(WCHAR) + buffers_size( pInput ) ))
        return SEC_E_INSUFFICIENT_MEMORY;
    r.req->Flags = fContextReq;
    r.req->Credential = cred ? cred->lsa_handle : 0;
    r.req->Context = ctx ? ctx->lsa_handle : 0;
    kerb_request_string( &r, &r.req->Target, target, target_len );
    if ((status = kerb_request_buffers( &r, pInput )) != SEC_E_OK)
    {
        HeapFree( GetProcessHeap(), 0, r.req );
        return status;
    }

    status = kerb_call( &r, &reply, &reply_len );
    if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED)
    {
        const KERB_SSP_BUFFER *token = reply->BufferCount ? &reply->Buffers[0] : NULL;
        const BYTE *bytes = token ? reply_bytes( reply, reply_len, token->Offset, token->Length ) : NULL;
        ULONG attrs = reply->ContextAttributes;
        ULONG len = bytes ? token->Length : 0;

        if (fContextReq & ISC_REQ_ALLOCATE_MEMORY) /* same bit as ASC_REQ_ALLOCATE_MEMORY */
        {
            if (len && !(out->pvBuffer = HeapAlloc( GetProcessHeap(), 0, len ))) status = SEC_E_INSUFFICIENT_MEMORY;
            else if (!len) out->pvBuffer = NULL;
            attrs |= accept ? ASC_RET_ALLOCATED_MEMORY : ISC_RET_ALLOCATED_MEMORY;
        }
        else if (len > out->cbBuffer || (len && !out->pvBuffer))
            status = SEC_E_BUFFER_TOO_SMALL;

        if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED)
        {
            if (len) memcpy( out->pvBuffer, bytes, len );
            out->cbBuffer = len;
            if (!ctx)
            {
                if (!(new_ctx = HeapAlloc( GetProcessHeap(), 0, sizeof(*new_ctx) )))
                    status = SEC_E_INSUFFICIENT_MEMORY;
                else
                {
                    new_ctx->lsa_handle = reply->Context;
                    ctx = new_ctx;
                }
            }
            else
                ctx->lsa_handle = reply->Context;
        }
        if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED)
        {
            phNewContext->dwLower = (ULONG_PTR)ctx;
            phNewContext->dwUpper = 0;
            if (pfContextAttr) *pfContextAttr = attrs;
            set_expiry( ptsExpiry, reply->Expiry );
        }
    }
    if (reply) LsaFreeReturnBuffer( reply );
    return status;
}

/***********************************************************************
 *              InitializeSecurityContextW
 */
static SECURITY_STATUS SEC_ENTRY kerberos_InitializeSecurityContextW(CredHandle *phCredential, CtxtHandle *phContext, SEC_WCHAR *pszTargetName,
        ULONG fContextReq, ULONG Reserved1, ULONG TargetDataRep, SecBufferDesc *pInput, ULONG Reserved2, CtxtHandle *phNewContext,
        SecBufferDesc *pOutput, ULONG *pfContextAttr, TimeStamp *ptsExpiry)
{
    TRACE("(%p %p %s 0x%08lx %lu %lu %p %lu %p %p %p %p)\n", phCredential, phContext, debugstr_w(pszTargetName),
          fContextReq, Reserved1, TargetDataRep, pInput, Reserved2, phNewContext, pOutput, pfContextAttr, ptsExpiry);
    return context_call( FALSE, phCredential, phContext, pszTargetName, fContextReq, pInput, phNewContext,
                         pOutput, pfContextAttr, ptsExpiry );
}

/***********************************************************************
 *              InitializeSecurityContextA
 */
static SECURITY_STATUS SEC_ENTRY kerberos_InitializeSecurityContextA(CredHandle *phCredential, CtxtHandle *phContext, SEC_CHAR *pszTargetName,
        ULONG fContextReq, ULONG Reserved1, ULONG TargetDataRep, SecBufferDesc *pInput, ULONG Reserved2, CtxtHandle *phNewContext,
        SecBufferDesc *pOutput, ULONG *pfContextAttr, TimeStamp *ptsExpiry)
{
    WCHAR *target = NULL;
    SECURITY_STATUS status;

    TRACE("%p %p %s 0x%08lx %lu %lu %p %lu %p %p %p %p\n", phCredential, phContext, debugstr_a(pszTargetName),
          fContextReq, Reserved1, TargetDataRep, pInput, Reserved2, phNewContext, pOutput, pfContextAttr, ptsExpiry);

    if (pszTargetName && !(target = strdupAtoW( pszTargetName, -1, CP_ACP ))) return SEC_E_INSUFFICIENT_MEMORY;
    status = kerberos_InitializeSecurityContextW( phCredential, phContext, target, fContextReq, Reserved1, TargetDataRep,
                                                  pInput, Reserved2, phNewContext, pOutput, pfContextAttr, ptsExpiry );
    HeapFree( GetProcessHeap(), 0, target );
    return status;
}

/***********************************************************************
 *              AcceptSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY kerberos_AcceptSecurityContext(CredHandle *phCredential, CtxtHandle *phContext, SecBufferDesc *pInput,
        ULONG fContextReq, ULONG TargetDataRep, CtxtHandle *phNewContext, SecBufferDesc *pOutput, ULONG *pfContextAttr, TimeStamp *ptsExpiry)
{
    TRACE("(%p %p %p 0x%08lx %lu %p %p %p %p)\n", phCredential, phContext, pInput, fContextReq, TargetDataRep,
          phNewContext, pOutput, pfContextAttr, ptsExpiry);
    return context_call( TRUE, phCredential, phContext, NULL, fContextReq, pInput, phNewContext,
                         pOutput, pfContextAttr, ptsExpiry );
}

/***********************************************************************
 *              CompleteAuthToken
 */
static SECURITY_STATUS SEC_ENTRY kerberos_CompleteAuthToken(CtxtHandle *phContext, SecBufferDesc *pToken)
{
    TRACE("(%p %p)\n", phContext, pToken);
    if (!phContext) return SEC_E_INVALID_HANDLE;
    if (!pToken) return SEC_E_INVALID_TOKEN;
    return SEC_E_OK;
}

static SECURITY_STATUS simple_call( ULONG type, ULONGLONG cred, ULONGLONG ctx )
{
    struct kerb_request r;
    KERB_SSP_RESPONSE *reply;
    SECURITY_STATUS status;
    ULONG reply_len;

    if (!kerb_request_init( &r, type, 0 )) return SEC_E_INSUFFICIENT_MEMORY;
    r.req->Credential = cred;
    r.req->Context = ctx;
    status = kerb_call( &r, &reply, &reply_len );
    if (reply) LsaFreeReturnBuffer( reply );
    return status;
}

/***********************************************************************
 *              DeleteSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY kerberos_DeleteSecurityContext(CtxtHandle *phContext)
{
    struct kerb_handle *ctx = get_handle( phContext );
    SECURITY_STATUS status;

    TRACE("(%p)\n", phContext);
    if (!ctx) return SEC_E_INVALID_HANDLE;
    status = simple_call( KerbSspDeleteContext, 0, ctx->lsa_handle );
    HeapFree( GetProcessHeap(), 0, ctx );
    phContext->dwLower = phContext->dwUpper = 0;
    return status;
}

/***********************************************************************
 *              FreeCredentialsHandle
 */
static SECURITY_STATUS SEC_ENTRY kerberos_FreeCredentialsHandle(PCredHandle phCredential)
{
    struct kerb_handle *cred = get_handle( phCredential );
    SECURITY_STATUS status;

    TRACE("(%p)\n", phCredential);
    if (!cred) return SEC_E_INVALID_HANDLE;
    status = simple_call( KerbSspFreeCredentials, cred->lsa_handle, 0 );
    HeapFree( GetProcessHeap(), 0, cred );
    phCredential->dwLower = phCredential->dwUpper = 0;
    return status;
}

/* Fetches an attribute's data from lsass */
static SECURITY_STATUS query_attribute( CtxtHandle *phContext, ULONG attribute, KERB_SSP_RESPONSE **reply,
                                        const BYTE **data, ULONG *len )
{
    struct kerb_handle *ctx = get_handle( phContext );
    struct kerb_request r;
    SECURITY_STATUS status;
    ULONG reply_len;

    *reply = NULL;
    if (!ctx) return SEC_E_INVALID_HANDLE;
    if (!kerb_request_init( &r, KerbSspQueryContextAttributes, 0 )) return SEC_E_INSUFFICIENT_MEMORY;
    r.req->Context = ctx->lsa_handle;
    r.req->Attribute = attribute;
    status = kerb_call( &r, reply, &reply_len );
    if (status == SEC_E_OK)
    {
        *len = (*reply)->Data.Length;
        if (!(*data = reply_bytes( *reply, reply_len, (*reply)->Data.Offset, *len ))) status = SEC_E_INTERNAL_ERROR;
    }
    return status;
}

static SECURITY_STATUS query_context_attributes( CtxtHandle *phContext, ULONG ulAttribute, void *pBuffer, BOOL unicode )
{
    KERB_SSP_RESPONSE *reply = NULL;
    const BYTE *data;
    ULONG len;
    SECURITY_STATUS status;

    if (!pBuffer) return SEC_E_INVALID_TOKEN;

    switch (ulAttribute)
    {
    case SECPKG_ATTR_PACKAGE_INFO:
    case SECPKG_ATTR_NEGOTIATION_INFO:
    {
        SecPkgInfoW *info;
        ULONG name_len, comment_len, size;

        if (!get_handle( phContext )) return SEC_E_INVALID_HANDLE;
        if (unicode)
        {
            name_len = (lstrlenW( infoW.Name ) + 1) * sizeof(WCHAR);
            comment_len = (lstrlenW( infoW.Comment ) + 1) * sizeof(WCHAR);
        }
        else
        {
            name_len = lstrlenA( infoA.Name ) + 1;
            comment_len = lstrlenA( infoA.Comment ) + 1;
        }
        size = sizeof(SecPkgInfoW) + name_len + comment_len;
        if (!(info = HeapAlloc( GetProcessHeap(), 0, size ))) return SEC_E_INSUFFICIENT_MEMORY;
        if (unicode)
        {
            *info = infoW;
            info->Name = (WCHAR *)(info + 1);
            memcpy( info->Name, infoW.Name, name_len );
            info->Comment = (WCHAR *)((BYTE *)info->Name + name_len);
            memcpy( info->Comment, infoW.Comment, comment_len );
        }
        else
        {
            SecPkgInfoA *infoa = (SecPkgInfoA *)info;
            *infoa = infoA;
            infoa->Name = (char *)(infoa + 1);
            memcpy( infoa->Name, infoA.Name, name_len );
            infoa->Comment = infoa->Name + name_len;
            memcpy( infoa->Comment, infoA.Comment, comment_len );
        }
        if (ulAttribute == SECPKG_ATTR_PACKAGE_INFO)
            ((SecPkgContext_PackageInfoW *)pBuffer)->PackageInfo = info;
        else
        {
            ((SecPkgContext_NegotiationInfoW *)pBuffer)->PackageInfo = info;
            ((SecPkgContext_NegotiationInfoW *)pBuffer)->NegotiationState = SECPKG_NEGOTIATION_COMPLETE;
        }
        return SEC_E_OK;
    }
    case SECPKG_ATTR_SIZES:
        status = query_attribute( phContext, ulAttribute, &reply, &data, &len );
        if (status == SEC_E_OK)
        {
            if (len != sizeof(SecPkgContext_Sizes)) status = SEC_E_INTERNAL_ERROR;
            else memcpy( pBuffer, data, len );
        }
        break;
    case SECPKG_ATTR_SESSION_KEY:
    {
        SecPkgContext_SessionKey *key = pBuffer;
        status = query_attribute( phContext, ulAttribute, &reply, &data, &len );
        if (status == SEC_E_OK)
        {
            if (!(key->SessionKey = HeapAlloc( GetProcessHeap(), 0, max(len, 1) ))) status = SEC_E_INSUFFICIENT_MEMORY;
            else
            {
                memcpy( key->SessionKey, data, len );
                key->SessionKeyLength = len;
            }
        }
        break;
    }
    case SECPKG_ATTR_NAMES:
        status = query_attribute( phContext, ulAttribute, &reply, &data, &len );
        if (status == SEC_E_OK)
        {
            if (len < sizeof(WCHAR) || (len & 1)) status = SEC_E_INTERNAL_ERROR;
            else if (unicode)
            {
                SecPkgContext_NamesW *names = pBuffer;
                if (!(names->sUserName = HeapAlloc( GetProcessHeap(), 0, len ))) status = SEC_E_INSUFFICIENT_MEMORY;
                else memcpy( names->sUserName, data, len );
            }
            else
            {
                SecPkgContext_NamesA *names = pBuffer;
                int count = WideCharToMultiByte( CP_ACP, 0, (const WCHAR *)data, len / sizeof(WCHAR), NULL, 0, NULL, NULL );
                if (!(names->sUserName = HeapAlloc( GetProcessHeap(), 0, count + 1 ))) status = SEC_E_INSUFFICIENT_MEMORY;
                else
                {
                    WideCharToMultiByte( CP_ACP, 0, (const WCHAR *)data, len / sizeof(WCHAR), names->sUserName, count, NULL, NULL );
                    names->sUserName[count] = 0;
                }
            }
        }
        break;
    default:
        FIXME("unsupported attribute %lu\n", ulAttribute);
        return SEC_E_UNSUPPORTED_FUNCTION;
    }
    if (reply) LsaFreeReturnBuffer( reply );
    return status;
}

/***********************************************************************
 *              QueryContextAttributesW
 */
static SECURITY_STATUS SEC_ENTRY kerberos_QueryContextAttributesW(CtxtHandle *phContext, ULONG ulAttribute, void *pBuffer)
{
    TRACE("(%p %lu %p)\n", phContext, ulAttribute, pBuffer);
    return query_context_attributes( phContext, ulAttribute, pBuffer, TRUE );
}

/***********************************************************************
 *              QueryContextAttributesA
 */
static SECURITY_STATUS SEC_ENTRY kerberos_QueryContextAttributesA(CtxtHandle *phContext, ULONG ulAttribute, void *pBuffer)
{
    TRACE("(%p %lu %p)\n", phContext, ulAttribute, pBuffer);
    return query_context_attributes( phContext, ulAttribute, pBuffer, FALSE );
}

/***********************************************************************
 *              ImpersonateSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY kerberos_ImpersonateSecurityContext(CtxtHandle *phContext)
{
    FIXME("(%p): no token for Kerberos contexts yet\n", phContext);
    return phContext ? SEC_E_NO_IMPERSONATION : SEC_E_INVALID_HANDLE;
}

/***********************************************************************
 *              RevertSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY kerberos_RevertSecurityContext(CtxtHandle *phContext)
{
    FIXME("(%p)\n", phContext);
    return phContext ? SEC_E_NO_IMPERSONATION : SEC_E_INVALID_HANDLE;
}

/* Sends all of pMessage to lsass and writes the processed buffers back */
static SECURITY_STATUS message_call( ULONG type, CtxtHandle *phContext, ULONG qop, SecBufferDesc *pMessage,
                                     ULONG MessageSeqNo, ULONG *pfQOP )
{
    struct kerb_handle *ctx = get_handle( phContext );
    struct kerb_request r;
    KERB_SSP_RESPONSE *reply = NULL;
    SECURITY_STATUS status;
    ULONG reply_len, i;
    int stream = -1;

    if (!ctx) return SEC_E_INVALID_HANDLE;
    if (!pMessage || !pMessage->pBuffers) return SEC_E_INVALID_TOKEN;
    if (!kerb_request_init( &r, type, buffers_size( pMessage ) )) return SEC_E_INSUFFICIENT_MEMORY;
    r.req->Context = ctx->lsa_handle;
    r.req->Flags = qop;
    r.req->SequenceNumber = MessageSeqNo;
    if ((status = kerb_request_buffers( &r, pMessage )) != SEC_E_OK)
    {
        HeapFree( GetProcessHeap(), 0, r.req );
        return status;
    }

    status = kerb_call( &r, &reply, &reply_len );
    if (status != SEC_E_OK) goto done;
    if (reply->BufferCount != pMessage->cBuffers)
    {
        status = SEC_E_INTERNAL_ERROR;
        goto done;
    }

    /* Validate the reply before touching the caller's buffers */
    for (i = 0; i < reply->BufferCount; i++)
    {
        const KERB_SSP_BUFFER *buf = &reply->Buffers[i];
        if ((buf->BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_STREAM) stream = i;
        if (buf->Flags & KERB_SSP_BUFFER_IN_STREAM) continue;
        if (buf->Length > pMessage->pBuffers[i].cbBuffer ||
            !reply_bytes( reply, reply_len, buf->Offset, buf->Length ))
        {
            status = SEC_E_INTERNAL_ERROR;
            goto done;
        }
    }
    for (i = 0; i < reply->BufferCount; i++)
    {
        const KERB_SSP_BUFFER *buf = &reply->Buffers[i];
        if (buf->Flags & KERB_SSP_BUFFER_IN_STREAM) continue;
        if (buf->Length && !(pMessage->pBuffers[i].BufferType & SECBUFFER_READONLY))
            memcpy( pMessage->pBuffers[i].pvBuffer, (const BYTE *)reply + buf->Offset, buf->Length );
        pMessage->pBuffers[i].cbBuffer = buf->Length;
        pMessage->pBuffers[i].BufferType = buf->BufferType;
    }
    for (i = 0; i < reply->BufferCount; i++)
    {
        const KERB_SSP_BUFFER *buf = &reply->Buffers[i];
        const SecBuffer *s;
        if (!(buf->Flags & KERB_SSP_BUFFER_IN_STREAM)) continue;
        if (stream < 0) { status = SEC_E_INTERNAL_ERROR; goto done; }
        s = &pMessage->pBuffers[stream];
        if (buf->StreamOffset > s->cbBuffer || buf->Length > s->cbBuffer - buf->StreamOffset)
        {
            status = SEC_E_INTERNAL_ERROR;
            goto done;
        }
        pMessage->pBuffers[i].pvBuffer = (BYTE *)s->pvBuffer + buf->StreamOffset;
        pMessage->pBuffers[i].cbBuffer = buf->Length;
        pMessage->pBuffers[i].BufferType = buf->BufferType;
    }
    if (pfQOP) *pfQOP = reply->Qop;

done:
    if (reply) LsaFreeReturnBuffer( reply );
    return status;
}

/***********************************************************************
 *              MakeSignature
 */
static SECURITY_STATUS SEC_ENTRY kerberos_MakeSignature(CtxtHandle *phContext, ULONG fQOP, SecBufferDesc *pMessage, ULONG MessageSeqNo)
{
    TRACE("(%p 0x%08lx %p %lu)\n", phContext, fQOP, pMessage, MessageSeqNo);
    return message_call( KerbSspMakeSignature, phContext, fQOP, pMessage, MessageSeqNo, NULL );
}

/***********************************************************************
 *              VerifySignature
 */
static SECURITY_STATUS SEC_ENTRY kerberos_VerifySignature(CtxtHandle *phContext, SecBufferDesc *pMessage, ULONG MessageSeqNo, PULONG pfQOP)
{
    TRACE("(%p %p %lu %p)\n", phContext, pMessage, MessageSeqNo, pfQOP);
    return message_call( KerbSspVerifySignature, phContext, 0, pMessage, MessageSeqNo, pfQOP );
}

/***********************************************************************
 *              EncryptMessage
 */
static SECURITY_STATUS SEC_ENTRY kerberos_EncryptMessage(CtxtHandle *phContext, ULONG fQOP, SecBufferDesc *pMessage, ULONG MessageSeqNo)
{
    TRACE("(%p 0x%08lx %p %lu)\n", phContext, fQOP, pMessage, MessageSeqNo);
    return message_call( KerbSspSealMessage, phContext, fQOP, pMessage, MessageSeqNo, NULL );
}

/***********************************************************************
 *              DecryptMessage
 */
static SECURITY_STATUS SEC_ENTRY kerberos_DecryptMessage(CtxtHandle *phContext, SecBufferDesc *pMessage, ULONG MessageSeqNo, PULONG pfQOP)
{
    TRACE("(%p %p %lu %p)\n", phContext, pMessage, MessageSeqNo, pfQOP);
    return message_call( KerbSspUnsealMessage, phContext, 0, pMessage, MessageSeqNo, pfQOP );
}

static const SecurityFunctionTableA kerberosTableA = {
    1,
    NULL,   /* EnumerateSecurityPackagesA */
    kerberos_QueryCredentialsAttributesA,   /* QueryCredentialsAttributesA */
    kerberos_AcquireCredentialsHandleA,     /* AcquireCredentialsHandleA */
    kerberos_FreeCredentialsHandle,         /* FreeCredentialsHandle */
    NULL,   /* Reserved2 */
    kerberos_InitializeSecurityContextA,    /* InitializeSecurityContextA */
    kerberos_AcceptSecurityContext,         /* AcceptSecurityContext */
    kerberos_CompleteAuthToken,             /* CompleteAuthToken */
    kerberos_DeleteSecurityContext,         /* DeleteSecurityContext */
    NULL,  /* ApplyControlToken */
    kerberos_QueryContextAttributesA,       /* QueryContextAttributesA */
    kerberos_ImpersonateSecurityContext,    /* ImpersonateSecurityContext */
    kerberos_RevertSecurityContext,         /* RevertSecurityContext */
    kerberos_MakeSignature,                 /* MakeSignature */
    kerberos_VerifySignature,               /* VerifySignature */
    FreeContextBuffer,                      /* FreeContextBuffer */
    NULL,   /* QuerySecurityPackageInfoA */
    NULL,   /* Reserved3 */
    NULL,   /* Reserved4 */
    NULL,   /* ExportSecurityContext */
    NULL,   /* ImportSecurityContextA */
    NULL,   /* AddCredentialsA */
    NULL,   /* Reserved8 */
    NULL,   /* QuerySecurityContextToken */
    kerberos_EncryptMessage,                /* EncryptMessage */
    kerberos_DecryptMessage,                /* DecryptMessage */
    NULL,   /* SetContextAttributesA */
};

static const SecurityFunctionTableW kerberosTableW = {
    1,
    NULL,   /* EnumerateSecurityPackagesW */
    kerberos_QueryCredentialsAttributesW,   /* QueryCredentialsAttributesW */
    kerberos_AcquireCredentialsHandleW,     /* AcquireCredentialsHandleW */
    kerberos_FreeCredentialsHandle,         /* FreeCredentialsHandle */
    NULL,   /* Reserved2 */
    kerberos_InitializeSecurityContextW,    /* InitializeSecurityContextW */
    kerberos_AcceptSecurityContext,         /* AcceptSecurityContext */
    kerberos_CompleteAuthToken,             /* CompleteAuthToken */
    kerberos_DeleteSecurityContext,         /* DeleteSecurityContext */
    NULL,  /* ApplyControlToken */
    kerberos_QueryContextAttributesW,       /* QueryContextAttributesW */
    kerberos_ImpersonateSecurityContext,    /* ImpersonateSecurityContext */
    kerberos_RevertSecurityContext,         /* RevertSecurityContext */
    kerberos_MakeSignature,                 /* MakeSignature */
    kerberos_VerifySignature,               /* VerifySignature */
    FreeContextBuffer,                      /* FreeContextBuffer */
    NULL,   /* QuerySecurityPackageInfoW */
    NULL,   /* Reserved3 */
    NULL,   /* Reserved4 */
    NULL,   /* ExportSecurityContext */
    NULL,   /* ImportSecurityContextW */
    NULL,   /* AddCredentialsW */
    NULL,   /* Reserved8 */
    NULL,   /* QuerySecurityContextToken */
    kerberos_EncryptMessage,                /* EncryptMessage */
    kerberos_DecryptMessage,                /* DecryptMessage */
    NULL,   /* SetContextAttributesW */
};

#define KERBEROS_COMMENT \
    {'M','i','c','r','o','s','o','f','t',' ','K','e','r','b','e','r','o','s',' ','V','1','.','0',0}
static CHAR kerberos_comment_A[] = KERBEROS_COMMENT;
static WCHAR kerberos_comment_W[] = KERBEROS_COMMENT;

#define KERBEROS_NAME {'K','e','r','b','e','r','o','s',0}
static char kerberos_name_A[] = KERBEROS_NAME;
static WCHAR kerberos_name_W[] = KERBEROS_NAME;

#define CAPS \
    ( SECPKG_FLAG_INTEGRITY \
    | SECPKG_FLAG_PRIVACY \
    | SECPKG_FLAG_TOKEN_ONLY \
    | SECPKG_FLAG_DATAGRAM \
    | SECPKG_FLAG_CONNECTION \
    | SECPKG_FLAG_MULTI_REQUIRED \
    | SECPKG_FLAG_EXTENDED_ERROR \
    | SECPKG_FLAG_IMPERSONATION \
    | SECPKG_FLAG_ACCEPT_WIN32_NAME \
    | SECPKG_FLAG_NEGOTIABLE \
    | SECPKG_FLAG_GSS_COMPATIBLE \
    | SECPKG_FLAG_LOGON \
    | SECPKG_FLAG_MUTUAL_AUTH \
    | SECPKG_FLAG_DELEGATION \
    | SECPKG_FLAG_READONLY_WITH_CHECKSUM \
    | SECPKG_FLAG_RESTRICTED_TOKENS \
    | SECPKG_FLAG_APPCONTAINER_CHECKS)

static const SecPkgInfoW infoW = {
    CAPS,
    1,
    RPC_C_AUTHN_GSS_KERBEROS,
    KERBEROS_MAX_BUF,
    kerberos_name_W,
    kerberos_comment_W
};

static const SecPkgInfoA infoA = {
    CAPS,
    1,
    RPC_C_AUTHN_GSS_KERBEROS,
    KERBEROS_MAX_BUF,
    kerberos_name_A,
    kerberos_comment_A
};

void SECUR32_initKerberosSP(void)
{
    SecureProvider *provider = SECUR32_addProvider(&kerberosTableA, &kerberosTableW, NULL);
    SECUR32_addPackages(provider, 1, &infoA, &infoW);
}
