/*
 * Copyright 2005 Kai Blin
 * Copyright 2012 Hans Leidekker for CodeWeavers
 * Copyright 2026 Kreijstal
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
 *
 * The Negotiate package: SPNEGO (RFC 4178, MS-SPNG) over the Kerberos and
 * NTLM packages. The initiator tries Kerberos and falls back to NTLM; the
 * acceptor takes whichever the peer prefers, and also takes bare NTLMSSP
 * tokens as Windows does.
 */

#include "precomp.h"

#include <wine/debug.h>
WINE_DEFAULT_DEBUG_CHANNEL(secur32);

#define NEGO_MAX_TOKEN 48256

/* DER encodings of the mechanism OIDs, tag and length included */
static const BYTE oid_spnego[]  = {0x06,0x06,0x2b,0x06,0x01,0x05,0x05,0x02};
static const BYTE oid_ms_krb5[] = {0x06,0x09,0x2a,0x86,0x48,0x82,0xf7,0x12,0x01,0x02,0x02};
static const BYTE oid_krb5[]    = {0x06,0x09,0x2a,0x86,0x48,0x86,0xf7,0x12,0x01,0x02,0x02};
static const BYTE oid_ntlm[]    = {0x06,0x0a,0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x02,0x0a};

enum nego_state
{
    NEGSTATE_ACCEPT_COMPLETED  = 0,
    NEGSTATE_ACCEPT_INCOMPLETE = 1,
    NEGSTATE_REJECT            = 2,
    NEGSTATE_REQUEST_MIC       = 3,
    NEGSTATE_NONE              = -1
};

enum nego_mech
{
    MECH_NONE,
    MECH_KERBEROS,
    MECH_NTLM
};

struct nego_cred
{
    ULONG use;
    BOOL allow_krb;
    BOOL allow_ntlm;
    BOOL have_krb;          /* krb is valid */
    BOOL tried_krb;         /* outbound Kerberos is acquired on first use */
    BOOL have_ntlm;
    CredHandle krb;
    CredHandle ntlm;
    /* the explicit identity, kept for the deferred Kerberos acquisition */
    BOOL have_identity;
    SEC_WINNT_AUTH_IDENTITY_W identity;
};

struct nego_ctx
{
    struct nego_cred *cred;
    enum nego_mech mech;
    BOOL raw;               /* bare NTLMSSP: no SPNEGO framing */
    BOOL mech_first;        /* the mechanism is the initiator's first choice */
    BOOL inner_done;        /* the inner mechanism has completed */
    BOOL have_inner;
    BOOL mic_sent;
    BOOL mic_checked;
    BOOL complete;
    CtxtHandle inner;
    const BYTE *mech_oid;   /* the OID to name the mechanism with */
    ULONG mech_oid_len;
    BYTE *mech_list;        /* DER MechTypeList, what the MICs cover */
    ULONG mech_list_len;
    ULONG attrs;
};

/* Inner packages *********************************************************/

static const SecurityFunctionTableW *get_table( enum nego_mech mech )
{
    static const SecurityFunctionTableW *krb, *ntlm;
    SecurePackage *package;

    if (mech == MECH_KERBEROS)
    {
        if (!krb && (package = SECUR32_findPackageW( L"Kerberos" )) && package->provider)
            krb = &package->provider->fnTableW;
        return krb;
    }
    if (!ntlm && (package = SECUR32_findPackageW( L"NTLM" )) && package->provider)
        ntlm = &package->provider->fnTableW;
    return ntlm;
}

static const SecPkgInfoW *get_package_info( enum nego_mech mech )
{
    SecurePackage *package = SECUR32_findPackageW( mech == MECH_KERBEROS ? L"Kerberos" : L"NTLM" );
    return package ? &package->infoW : NULL;
}

static WCHAR *strndupW( const WCHAR *str, ULONG len )
{
    WCHAR *ret;
    if (!str) return NULL;
    if (!(ret = HeapAlloc( GetProcessHeap(), 0, (len + 1) * sizeof(WCHAR) ))) return NULL;
    memcpy( ret, str, len * sizeof(WCHAR) );
    ret[len] = 0;
    return ret;
}

static void free_identity( SEC_WINNT_AUTH_IDENTITY_W *id )
{
    HeapFree( GetProcessHeap(), 0, id->User );
    HeapFree( GetProcessHeap(), 0, id->Domain );
    if (id->Password)
    {
        SecureZeroMemory( id->Password, id->PasswordLength * sizeof(WCHAR) );
        HeapFree( GetProcessHeap(), 0, id->Password );
    }
    memset( id, 0, sizeof(*id) );
}

static void free_cred( struct nego_cred *cred )
{
    if (cred->have_krb) get_table( MECH_KERBEROS )->FreeCredentialsHandle( &cred->krb );
    if (cred->have_ntlm) ntlm_FreeCredentialsHandle( &cred->ntlm );
    free_identity( &cred->identity );
    HeapFree( GetProcessHeap(), 0, cred );
}

/* "kerberos,!ntlm": an unlisted package stays allowed unless excluded */
static BOOL package_excluded( const WCHAR *list, ULONG len, const WCHAR *name )
{
    ULONG name_len = lstrlenW( name ), i = 0;

    while (i < len)
    {
        ULONG start = i, end;
        while (i < len && list[i] != ',') i++;
        end = i++;
        while (start < end && list[start] == ' ') start++;
        if (start < end && list[start] == '!' && end - start - 1 == name_len &&
            !_wcsnicmp( list + start + 1, name, name_len ))
            return TRUE;
    }
    return FALSE;
}

/* Local accounts (".\user", "COMPUTER\user") never use Kerberos */
static BOOL is_local_domain( const WCHAR *domain, ULONG len )
{
    WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD size = ARRAYSIZE(computer);

    if (len == 1 && domain[0] == '.') return TRUE;
    if (!GetComputerNameW( computer, &size )) return FALSE;
    return len == size && !_wcsnicmp( domain, computer, len );
}

static BOOL acquire_kerberos( struct nego_cred *cred )
{
    const SecurityFunctionTableW *table;
    SECURITY_STATUS status;
    TimeStamp expiry;

    if (cred->tried_krb) return cred->have_krb;
    cred->tried_krb = TRUE;
    if (!cred->allow_krb || !(table = get_table( MECH_KERBEROS ))) return FALSE;
    if (cred->have_identity && cred->identity.Domain &&
        is_local_domain( cred->identity.Domain, cred->identity.DomainLength ))
        return FALSE;
    status = table->AcquireCredentialsHandleW( NULL, (SEC_WCHAR *)L"Kerberos", cred->use, NULL,
                                               cred->have_identity ? &cred->identity : NULL,
                                               NULL, NULL, &cred->krb, &expiry );
    TRACE( "Kerberos credentials: %08lx\n", status );
    cred->have_krb = (status == SEC_E_OK);
    return cred->have_krb;
}

/***********************************************************************
 *              QueryCredentialsAttributesA
 */
static SECURITY_STATUS SEC_ENTRY nego_QueryCredentialsAttributesA(
    PCredHandle phCredential, ULONG ulAttribute, PVOID pBuffer)
{
    FIXME("%p, %lu, %p\n", phCredential, ulAttribute, pBuffer);
    return SEC_E_UNSUPPORTED_FUNCTION;
}

/***********************************************************************
 *              QueryCredentialsAttributesW
 */
static SECURITY_STATUS SEC_ENTRY nego_QueryCredentialsAttributesW(
    PCredHandle phCredential, ULONG ulAttribute, PVOID pBuffer)
{
    FIXME("%p, %lu, %p\n", phCredential, ulAttribute, pBuffer);
    return SEC_E_UNSUPPORTED_FUNCTION;
}

/***********************************************************************
 *              AcquireCredentialsHandleW
 */
static SECURITY_STATUS SEC_ENTRY nego_AcquireCredentialsHandleW(
    SEC_WCHAR *pszPrincipal, SEC_WCHAR *pszPackage, ULONG fCredentialUse,
    PLUID pLogonID, PVOID pAuthData, SEC_GET_KEY_FN pGetKeyFn,
    PVOID pGetKeyArgument, PCredHandle phCredential, PTimeStamp ptsExpiry )
{
    static SEC_WCHAR ntlmW[] = {'N','T','L','M',0};
    SEC_WINNT_AUTH_IDENTITY_W plain, *identity = pAuthData;
    struct nego_cred *cred;
    SECURITY_STATUS ret;

    TRACE("%s, %s, 0x%08lx, %p, %p, %p, %p, %p, %p\n",
          debugstr_w(pszPrincipal), debugstr_w(pszPackage), fCredentialUse,
          pLogonID, pAuthData, pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry);

    if (!phCredential) return SEC_E_INVALID_HANDLE;
    if (!(cred = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*cred) )))
        return SEC_E_INSUFFICIENT_MEMORY;
    cred->use = fCredentialUse;
    cred->allow_krb = cred->allow_ntlm = TRUE;

    if (pAuthData)
    {
        const SEC_WINNT_AUTH_IDENTITY_EXW *ex = pAuthData;

        if (ex->Version == SEC_WINNT_AUTH_IDENTITY_VERSION)
        {
            /* the inner packages take the plain structure */
            plain.User = ex->User;
            plain.UserLength = ex->UserLength;
            plain.Domain = ex->Domain;
            plain.DomainLength = ex->DomainLength;
            plain.Password = ex->Password;
            plain.PasswordLength = ex->PasswordLength;
            plain.Flags = ex->Flags;
            identity = &plain;
            if (ex->PackageList && ex->PackageListLength)
            {
                if (package_excluded( ex->PackageList, ex->PackageListLength, L"kerberos" ))
                    cred->allow_krb = FALSE;
                if (package_excluded( ex->PackageList, ex->PackageListLength, L"ntlm" ))
                    cred->allow_ntlm = FALSE;
            }
        }
        if (identity->Flags & SEC_WINNT_AUTH_IDENTITY_ANSI)
        {
            FIXME("ANSI identity in the W function\n");
            HeapFree( GetProcessHeap(), 0, cred );
            return SEC_E_INVALID_TOKEN;
        }
        cred->have_identity = TRUE;
        cred->identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
        if ((identity->User && !(cred->identity.User = strndupW( identity->User, identity->UserLength ))) ||
            (identity->Domain && !(cred->identity.Domain = strndupW( identity->Domain, identity->DomainLength ))) ||
            (identity->Password && !(cred->identity.Password = strndupW( identity->Password, identity->PasswordLength ))))
        {
            free_cred( cred );
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        cred->identity.UserLength = identity->User ? identity->UserLength : 0;
        cred->identity.DomainLength = identity->Domain ? identity->DomainLength : 0;
        cred->identity.PasswordLength = identity->Password ? identity->PasswordLength : 0;
    }

    if (cred->allow_ntlm)
    {
        ret = ntlm_AcquireCredentialsHandleW( pszPrincipal, ntlmW, fCredentialUse, pLogonID,
                                              cred->have_identity ? &cred->identity : NULL,
                                              pGetKeyFn, pGetKeyArgument, &cred->ntlm, ptsExpiry );
        if (ret == SEC_E_OK)
        {
            NtlmCredentials *ntlm_cred = (NtlmCredentials *)cred->ntlm.dwLower;
            ntlm_cred->no_cached_credentials = (pAuthData == NULL);
            cred->have_ntlm = TRUE;
        }
        else TRACE( "no NTLM credentials: %08lx\n", ret );
    }

    /* Outbound Kerberos needs a KDC only once there is a target, so it is
     * acquired then; inbound credentials are local (a keytab) */
    if (fCredentialUse & SECPKG_CRED_INBOUND)
        acquire_kerberos( cred );

    if (!cred->have_ntlm && !cred->have_krb && !(cred->allow_krb && !cred->tried_krb))
    {
        free_cred( cred );
        return SEC_E_NO_CREDENTIALS;
    }

    phCredential->dwLower = (ULONG_PTR)cred;
    phCredential->dwUpper = 0;
    if (ptsExpiry && !cred->have_ntlm)
    {
        ptsExpiry->LowPart = 0xffffffff;
        ptsExpiry->HighPart = 0x7fffffff;
    }
    return SEC_E_OK;
}

/***********************************************************************
 *              AcquireCredentialsHandleA
 */
static SECURITY_STATUS SEC_ENTRY nego_AcquireCredentialsHandleA(
    SEC_CHAR *pszPrincipal, SEC_CHAR *pszPackage, ULONG fCredentialUse,
    PLUID pLogonID, PVOID pAuthData, SEC_GET_KEY_FN pGetKeyFn,
    PVOID pGetKeyArgument, PCredHandle phCredential, PTimeStamp ptsExpiry )
{
    SECURITY_STATUS ret = SEC_E_INSUFFICIENT_MEMORY;
    SEC_WCHAR *user = NULL, *domain = NULL, *passwd = NULL, *package = NULL, *principal = NULL;
    SEC_WINNT_AUTH_IDENTITY_W *identityW = NULL;
    int user_len = 0, domain_len = 0, passwd_len = 0;

    TRACE("%s, %s, 0x%08lx, %p, %p, %p, %p, %p, %p\n",
          debugstr_a(pszPrincipal), debugstr_a(pszPackage), fCredentialUse,
          pLogonID, pAuthData, pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry);

    if (pszPackage)
    {
        int package_len = MultiByteToWideChar( CP_ACP, 0, pszPackage, -1, NULL, 0 );
        package = HeapAlloc( GetProcessHeap(), 0, package_len * sizeof(SEC_WCHAR) );
        if (!package) return SEC_E_INSUFFICIENT_MEMORY;
        MultiByteToWideChar( CP_ACP, 0, pszPackage, -1, package, package_len );
    }
    if (pszPrincipal)
    {
        int len = MultiByteToWideChar( CP_ACP, 0, pszPrincipal, -1, NULL, 0 );
        if (!(principal = HeapAlloc( GetProcessHeap(), 0, len * sizeof(SEC_WCHAR) ))) goto done;
        MultiByteToWideChar( CP_ACP, 0, pszPrincipal, -1, principal, len );
    }
    if (pAuthData)
    {
        const SEC_WINNT_AUTH_IDENTITY_EXA *ex = pAuthData;
        const SEC_WINNT_AUTH_IDENTITY_A *identity = pAuthData;
        const unsigned char *u = identity->User, *d = identity->Domain, *p = identity->Password;
        ULONG ul = identity->UserLength, dl = identity->DomainLength, pl = identity->PasswordLength;
        ULONG flags = identity->Flags;

        if (ex->Version == SEC_WINNT_AUTH_IDENTITY_VERSION)
        {
            u = ex->User; d = ex->Domain; p = ex->Password;
            ul = ex->UserLength; dl = ex->DomainLength; pl = ex->PasswordLength;
            flags = ex->Flags;
            if (ex->PackageList) FIXME("package list ignored in the A function\n");
        }

        if (flags & SEC_WINNT_AUTH_IDENTITY_ANSI)
        {
            identityW = HeapAlloc( GetProcessHeap(), 0, sizeof(*identityW) );
            if (!identityW) goto done;

            if (u && ul)
            {
                user_len = MultiByteToWideChar( CP_ACP, 0, (LPCSTR)u, ul, NULL, 0 );
                user = HeapAlloc( GetProcessHeap(), 0, user_len * sizeof(SEC_WCHAR) );
                if (!user) goto done;
                MultiByteToWideChar( CP_ACP, 0, (LPCSTR)u, ul, user, user_len );
            }
            if (d && dl)
            {
                domain_len = MultiByteToWideChar( CP_ACP, 0, (LPCSTR)d, dl, NULL, 0 );
                domain = HeapAlloc( GetProcessHeap(), 0, domain_len * sizeof(SEC_WCHAR) );
                if (!domain) goto done;
                MultiByteToWideChar( CP_ACP, 0, (LPCSTR)d, dl, domain, domain_len );
            }
            if (p && pl)
            {
                passwd_len = MultiByteToWideChar( CP_ACP, 0, (LPCSTR)p, pl, NULL, 0 );
                passwd = HeapAlloc( GetProcessHeap(), 0, passwd_len * sizeof(SEC_WCHAR) );
                if (!passwd) goto done;
                MultiByteToWideChar( CP_ACP, 0, (LPCSTR)p, pl, passwd, passwd_len );
            }
            identityW->Flags          = SEC_WINNT_AUTH_IDENTITY_UNICODE;
            identityW->User           = user;
            identityW->UserLength     = user_len;
            identityW->Domain         = domain;
            identityW->DomainLength   = domain_len;
            identityW->Password       = passwd;
            identityW->PasswordLength = passwd_len;
        }
        else
        {
            if (!(identityW = HeapAlloc( GetProcessHeap(), 0, sizeof(*identityW) ))) goto done;
            identityW->Flags          = SEC_WINNT_AUTH_IDENTITY_UNICODE;
            identityW->User           = (unsigned short *)u;
            identityW->UserLength     = ul;
            identityW->Domain         = (unsigned short *)d;
            identityW->DomainLength   = dl;
            identityW->Password       = (unsigned short *)p;
            identityW->PasswordLength = pl;
        }
    }
    ret = nego_AcquireCredentialsHandleW( principal, package, fCredentialUse, pLogonID, identityW,
                                          pGetKeyFn, pGetKeyArgument, phCredential, ptsExpiry );
done:
    HeapFree( GetProcessHeap(), 0, package );
    HeapFree( GetProcessHeap(), 0, principal );
    HeapFree( GetProcessHeap(), 0, user );
    HeapFree( GetProcessHeap(), 0, domain );
    if (passwd)
    {
        SecureZeroMemory( passwd, passwd_len * sizeof(SEC_WCHAR) );
        HeapFree( GetProcessHeap(), 0, passwd );
    }
    HeapFree( GetProcessHeap(), 0, identityW );
    return ret;
}

/* DER ********************************************************************/

static ULONG der_header_size( ULONG len )
{
    if (len < 0x80) return 2;
    if (len < 0x100) return 3;
    if (len < 0x10000) return 4;
    return 5;
}

static BYTE *der_put_header( BYTE *p, BYTE tag, ULONG len )
{
    *p++ = tag;
    if (len < 0x80) *p++ = (BYTE)len;
    else if (len < 0x100) { *p++ = 0x81; *p++ = (BYTE)len; }
    else if (len < 0x10000) { *p++ = 0x82; *p++ = (BYTE)(len >> 8); *p++ = (BYTE)len; }
    else { *p++ = 0x83; *p++ = (BYTE)(len >> 16); *p++ = (BYTE)(len >> 8); *p++ = (BYTE)len; }
    return p;
}

struct der
{
    const BYTE *p, *end;
};

/* Reads one element: *tlv and *tlv_len cover it whole, *content and *len its value */
static BOOL der_next( struct der *d, BYTE *tag, const BYTE **content, ULONG *len,
                      const BYTE **tlv, ULONG *tlv_len )
{
    const BYTE *p = d->p;
    ULONG n, l = 0;

    if (d->end - p < 2) return FALSE;
    *tag = *p++;
    if (*p < 0x80) l = *p++;
    else
    {
        n = *p++ & 0x7f;
        if (!n || n > 3 || (ULONG)(d->end - p) < n) return FALSE;
        while (n--) l = (l << 8) | *p++;
    }
    if ((ULONG)(d->end - p) < l) return FALSE;
    if (tlv) *tlv = d->p;
    if (tlv_len) *tlv_len = (ULONG)(p + l - d->p);
    *content = p;
    *len = l;
    d->p = p + l;
    return TRUE;
}

static BOOL der_enter( const BYTE *data, ULONG len, BYTE tag, struct der *inner )
{
    struct der d = { data, data + len };
    const BYTE *content;
    ULONG content_len;
    BYTE t;

    if (!der_next( &d, &t, &content, &content_len, NULL, NULL ) || t != tag) return FALSE;
    inner->p = content;
    inner->end = content + content_len;
    return TRUE;
}

static BOOL oid_equal( const BYTE *tlv, ULONG len, const BYTE *oid, ULONG oid_len )
{
    return len == oid_len && !memcmp( tlv, oid, len );
}

static enum nego_mech mech_from_oid( const BYTE *tlv, ULONG len )
{
    if (oid_equal( tlv, len, oid_ms_krb5, sizeof(oid_ms_krb5) ) ||
        oid_equal( tlv, len, oid_krb5, sizeof(oid_krb5) ))
        return MECH_KERBEROS;
    if (oid_equal( tlv, len, oid_ntlm, sizeof(oid_ntlm) ))
        return MECH_NTLM;
    return MECH_NONE;
}

struct neg_token
{
    BOOL init;
    const BYTE *mech_list;      /* NegTokenInit: the MechTypeList element */
    ULONG mech_list_len;
    int state;                  /* NegTokenResp */
    const BYTE *mech;           /* NegTokenResp: supportedMech element */
    ULONG mech_len;
    const BYTE *token;
    ULONG token_len;
    const BYTE *mic;
    ULONG mic_len;
};

static BOOL parse_neg_token( const BYTE *data, ULONG len, struct neg_token *tok )
{
    struct der outer, seq, field;
    const BYTE *content, *tlv;
    ULONG content_len, tlv_len;
    BYTE tag;

    memset( tok, 0, sizeof(*tok) );
    tok->state = NEGSTATE_NONE;

    if (len && data[0] == 0x60)
    {
        /* InitialContextToken: thisMech, then [0] NegTokenInit */
        if (!der_enter( data, len, 0x60, &outer )) return FALSE;
        if (!der_next( &outer, &tag, &content, &content_len, &tlv, &tlv_len ) ||
            !oid_equal( tlv, tlv_len, oid_spnego, sizeof(oid_spnego) ))
            return FALSE;
        if (!der_next( &outer, &tag, &content, &content_len, NULL, NULL ) || tag != 0xa0) return FALSE;
        if (!der_enter( content, content_len, 0x30, &seq )) return FALSE;
        tok->init = TRUE;
    }
    else if (len && data[0] == 0xa1)
    {
        if (!der_enter( data, len, 0xa1, &outer )) return FALSE;
        if (!der_enter( outer.p, (ULONG)(outer.end - outer.p), 0x30, &seq )) return FALSE;
    }
    else return FALSE;

    while (seq.p < seq.end)
    {
        if (!der_next( &seq, &tag, &content, &content_len, NULL, NULL )) return FALSE;
        field.p = content;
        field.end = content + content_len;

        if (tok->init)
        {
            switch (tag)
            {
            case 0xa0: /* mechTypes */
                if (!der_next( &field, &tag, &content, &content_len, &tlv, &tlv_len ) || tag != 0x30)
                    return FALSE;
                tok->mech_list = tlv;
                tok->mech_list_len = tlv_len;
                break;
            case 0xa2: /* mechToken */
                if (!der_next( &field, &tag, &content, &content_len, NULL, NULL ) || tag != 0x04)
                    return FALSE;
                tok->token = content;
                tok->token_len = content_len;
                break;
            case 0xa3: /* mechListMIC, or negHints of NegTokenInit2 */
                if (der_next( &field, &tag, &content, &content_len, NULL, NULL ) && tag == 0x04)
                {
                    tok->mic = content;
                    tok->mic_len = content_len;
                }
                break;
            default: /* reqFlags, mechListMIC of NegTokenInit2 */
                break;
            }
        }
        else
        {
            switch (tag)
            {
            case 0xa0: /* negState */
                if (!der_next( &field, &tag, &content, &content_len, NULL, NULL ) || tag != 0x0a ||
                    content_len != 1)
                    return FALSE;
                tok->state = content[0];
                break;
            case 0xa1: /* supportedMech */
                if (!der_next( &field, &tag, &content, &content_len, &tlv, &tlv_len ) || tag != 0x06)
                    return FALSE;
                tok->mech = tlv;
                tok->mech_len = tlv_len;
                break;
            case 0xa2: /* responseToken */
                if (!der_next( &field, &tag, &content, &content_len, NULL, NULL ) || tag != 0x04)
                    return FALSE;
                tok->token = content;
                tok->token_len = content_len;
                break;
            case 0xa3: /* mechListMIC */
                if (!der_next( &field, &tag, &content, &content_len, NULL, NULL ) || tag != 0x04)
                    return FALSE;
                tok->mic = content;
                tok->mic_len = content_len;
                break;
            default:
                break;
            }
        }
    }
    return TRUE;
}

/* NegTokenInit: [APPLICATION 0] { spnego OID, [0] SEQUENCE { [0] mechTypes, [2] mechToken } } */
static BYTE *build_neg_token_init( const BYTE *mech_list, ULONG mech_list_len, const BYTE *token,
                                   ULONG token_len, ULONG *ret_len )
{
    ULONG types = der_header_size( mech_list_len ) + mech_list_len;
    ULONG octets = token ? der_header_size( token_len ) + token_len : 0;
    ULONG tok = token ? der_header_size( octets ) + octets : 0;
    ULONG seq = types + tok;
    ULONG ctx0 = der_header_size( seq ) + seq;
    ULONG app = sizeof(oid_spnego) + der_header_size( ctx0 ) + ctx0;
    ULONG total = der_header_size( app ) + app;
    BYTE *buf, *p;

    if (!(buf = HeapAlloc( GetProcessHeap(), 0, total ))) return NULL;
    p = der_put_header( buf, 0x60, app );
    memcpy( p, oid_spnego, sizeof(oid_spnego) );
    p += sizeof(oid_spnego);
    p = der_put_header( p, 0xa0, ctx0 );
    p = der_put_header( p, 0x30, seq );
    p = der_put_header( p, 0xa0, mech_list_len );
    memcpy( p, mech_list, mech_list_len );
    p += mech_list_len;
    if (token)
    {
        p = der_put_header( p, 0xa2, octets );
        p = der_put_header( p, 0x04, token_len );
        memcpy( p, token, token_len );
        p += token_len;
    }
    *ret_len = (ULONG)(p - buf);
    return buf;
}

/* NegTokenResp: [1] SEQUENCE { [0] negState, [1] supportedMech, [2] responseToken, [3] mechListMIC } */
static BYTE *build_neg_token_resp( int state, const BYTE *mech, ULONG mech_len, const BYTE *token,
                                   ULONG token_len, const BYTE *mic, ULONG mic_len, ULONG *ret_len )
{
    ULONG s = state != NEGSTATE_NONE ? 2 + 3 : 0;
    ULONG m = mech ? der_header_size( mech_len ) + mech_len : 0;
    ULONG t_oct = token ? der_header_size( token_len ) + token_len : 0;
    ULONG t = token ? der_header_size( t_oct ) + t_oct : 0;
    ULONG c_oct = mic ? der_header_size( mic_len ) + mic_len : 0;
    ULONG c = mic ? der_header_size( c_oct ) + c_oct : 0;
    ULONG seq = s + m + t + c;
    ULONG outer = der_header_size( seq ) + seq;
    ULONG total = der_header_size( outer ) + outer;
    BYTE *buf, *p;

    if (!(buf = HeapAlloc( GetProcessHeap(), 0, total ))) return NULL;
    p = der_put_header( buf, 0xa1, outer );
    p = der_put_header( p, 0x30, seq );
    if (state != NEGSTATE_NONE)
    {
        p = der_put_header( p, 0xa0, 3 );
        p = der_put_header( p, 0x0a, 1 );
        *p++ = (BYTE)state;
    }
    if (mech)
    {
        p = der_put_header( p, 0xa1, mech_len );
        memcpy( p, mech, mech_len );
        p += mech_len;
    }
    if (token)
    {
        p = der_put_header( p, 0xa2, t_oct );
        p = der_put_header( p, 0x04, token_len );
        memcpy( p, token, token_len );
        p += token_len;
    }
    if (mic)
    {
        p = der_put_header( p, 0xa3, c_oct );
        p = der_put_header( p, 0x04, mic_len );
        memcpy( p, mic, mic_len );
        p += mic_len;
    }
    *ret_len = (ULONG)(p - buf);
    return buf;
}

/* Contexts ***************************************************************/

static void free_ctx( struct nego_ctx *ctx )
{
    if (ctx->have_inner) get_table( ctx->mech )->DeleteSecurityContext( &ctx->inner );
    HeapFree( GetProcessHeap(), 0, ctx->mech_list );
    HeapFree( GetProcessHeap(), 0, ctx );
}

static struct nego_ctx *get_ctx( const CtxtHandle *handle )
{
    if (!handle || !handle->dwLower) return NULL;
    return (struct nego_ctx *)handle->dwLower;
}

static BOOL set_mech_list( struct nego_ctx *ctx, const BYTE *list, ULONG len )
{
    if (!(ctx->mech_list = HeapAlloc( GetProcessHeap(), 0, len ))) return FALSE;
    memcpy( ctx->mech_list, list, len );
    ctx->mech_list_len = len;
    return TRUE;
}

/* Runs one step of the inner mechanism. The other buffers of the caller's
 * input (channel bindings...) go along with the token. */
static SECURITY_STATUS inner_step( struct nego_ctx *ctx, BOOL accept, const WCHAR *target, ULONG req,
                                   const SecBufferDesc *caller_in, const BYTE *token, ULONG token_len,
                                   BYTE **out, ULONG *out_len, TimeStamp *expiry )
{
    const SecurityFunctionTableW *table = get_table( ctx->mech );
    const SecPkgInfoW *info = get_package_info( ctx->mech );
    SecBuffer in_bufs[8], out_buf;
    SecBufferDesc in_desc, out_desc;
    CredHandle *cred = ctx->mech == MECH_KERBEROS ? &ctx->cred->krb : &ctx->cred->ntlm;
    ULONG attrs = 0, i, n = 0;
    SECURITY_STATUS status;
    BOOL have_token = FALSE;

    *out = NULL;
    *out_len = 0;
    if (!table || !info) return SEC_E_SECPKG_NOT_FOUND;

    if (caller_in)
    {
        for (i = 0; i < caller_in->cBuffers && n < ARRAYSIZE(in_bufs) - 1; i++)
        {
            if ((caller_in->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_TOKEN)
            {
                if (have_token) continue;
                have_token = TRUE;
                if (!token) continue;
                in_bufs[n].BufferType = SECBUFFER_TOKEN;
                in_bufs[n].cbBuffer = token_len;
                in_bufs[n++].pvBuffer = (void *)token;
            }
            else in_bufs[n++] = caller_in->pBuffers[i];
        }
    }
    if (!have_token && token)
    {
        in_bufs[n].BufferType = SECBUFFER_TOKEN;
        in_bufs[n].cbBuffer = token_len;
        in_bufs[n++].pvBuffer = (void *)token;
    }
    in_desc.ulVersion = SECBUFFER_VERSION;
    in_desc.cBuffers = n;
    in_desc.pBuffers = in_bufs;

    out_buf.BufferType = SECBUFFER_TOKEN;
    out_buf.cbBuffer = info->cbMaxToken;
    if (!(out_buf.pvBuffer = HeapAlloc( GetProcessHeap(), 0, info->cbMaxToken ))) return SEC_E_INSUFFICIENT_MEMORY;
    out_desc.ulVersion = SECBUFFER_VERSION;
    out_desc.cBuffers = 1;
    out_desc.pBuffers = &out_buf;

    req &= ~ISC_REQ_ALLOCATE_MEMORY; /* == ASC_REQ_ALLOCATE_MEMORY */
    if (accept)
        status = table->AcceptSecurityContext( cred, ctx->have_inner ? &ctx->inner : NULL,
                                               n ? &in_desc : NULL, req, SECURITY_NATIVE_DREP,
                                               &ctx->inner, &out_desc, &attrs, expiry );
    else
        status = table->InitializeSecurityContextW( ctx->have_inner ? NULL : cred,
                                                    ctx->have_inner ? &ctx->inner : NULL,
                                                    (SEC_WCHAR *)target, req, 0, SECURITY_NATIVE_DREP,
                                                    n ? &in_desc : NULL, 0, &ctx->inner, &out_desc,
                                                    &attrs, expiry );
    if (status == SEC_I_COMPLETE_NEEDED || status == SEC_I_COMPLETE_AND_CONTINUE)
    {
        table->CompleteAuthToken( &ctx->inner, &out_desc );
        status = status == SEC_I_COMPLETE_NEEDED ? SEC_E_OK : SEC_I_CONTINUE_NEEDED;
    }
    if (status == SEC_E_OK || status == SEC_I_CONTINUE_NEEDED)
    {
        ctx->have_inner = TRUE;
        ctx->attrs = attrs;
        if (status == SEC_E_OK) ctx->inner_done = TRUE;
        if (out_buf.cbBuffer)
        {
            *out = out_buf.pvBuffer;
            *out_len = out_buf.cbBuffer;
            return status;
        }
    }
    else TRACE( "inner %s failed: %08lx\n", ctx->mech == MECH_KERBEROS ? "Kerberos" : "NTLM", status );
    HeapFree( GetProcessHeap(), 0, out_buf.pvBuffer );
    return status;
}

/* MS-SPNG 3.3.5.1: the NTLM RC4 key state (and with a MIC in the exchange,
 * the sequence numbers) of the first application message are those before
 * the mechListMIC, so the MIC processing must leave no trace */
struct ntlm_crypt_state
{
    ULONG seq_num, send_seq_no, recv_seq_no;
    arc4_info a4i, send_a4i, recv_a4i;
};

static void ntlm_save_crypt( struct nego_ctx *ctx, struct ntlm_crypt_state *state )
{
    PNegoHelper helper = (PNegoHelper)ctx->inner.dwLower;

    memset( state, 0, sizeof(*state) );
    if (ctx->mech != MECH_NTLM || !helper) return;
    state->seq_num = helper->crypt.ntlm.seq_num;
    state->send_seq_no = helper->crypt.ntlm2.send_seq_no;
    state->recv_seq_no = helper->crypt.ntlm2.recv_seq_no;
    if (helper->crypt.ntlm.a4i) state->a4i = *helper->crypt.ntlm.a4i;
    if (helper->crypt.ntlm2.send_a4i) state->send_a4i = *helper->crypt.ntlm2.send_a4i;
    if (helper->crypt.ntlm2.recv_a4i) state->recv_a4i = *helper->crypt.ntlm2.recv_a4i;
}

static void ntlm_restore_crypt( struct nego_ctx *ctx, const struct ntlm_crypt_state *state )
{
    PNegoHelper helper = (PNegoHelper)ctx->inner.dwLower;

    if (ctx->mech != MECH_NTLM || !helper) return;
    helper->crypt.ntlm.seq_num = state->seq_num;
    helper->crypt.ntlm2.send_seq_no = state->send_seq_no;
    helper->crypt.ntlm2.recv_seq_no = state->recv_seq_no;
    if (helper->crypt.ntlm.a4i) *helper->crypt.ntlm.a4i = state->a4i;
    if (helper->crypt.ntlm2.send_a4i) *helper->crypt.ntlm2.send_a4i = state->send_a4i;
    if (helper->crypt.ntlm2.recv_a4i) *helper->crypt.ntlm2.recv_a4i = state->recv_a4i;
}

static SECURITY_STATUS make_mic( struct nego_ctx *ctx, BYTE **mic, ULONG *mic_len )
{
    const SecurityFunctionTableW *table = get_table( ctx->mech );
    SecPkgContext_Sizes sizes;
    SecBuffer bufs[2];
    SecBufferDesc desc;
    SECURITY_STATUS status;

    *mic = NULL;
    if ((status = table->QueryContextAttributesW( &ctx->inner, SECPKG_ATTR_SIZES, &sizes )) != SEC_E_OK)
        return status;
    bufs[0].BufferType = SECBUFFER_DATA;
    bufs[0].cbBuffer = ctx->mech_list_len;
    bufs[0].pvBuffer = ctx->mech_list;
    bufs[1].BufferType = SECBUFFER_TOKEN;
    bufs[1].cbBuffer = sizes.cbMaxSignature;
    if (!(bufs[1].pvBuffer = HeapAlloc( GetProcessHeap(), 0, max(sizes.cbMaxSignature, 1) )))
        return SEC_E_INSUFFICIENT_MEMORY;
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 2;
    desc.pBuffers = bufs;
    status = table->MakeSignature( &ctx->inner, 0, &desc, 0 );
    if (status != SEC_E_OK)
    {
        HeapFree( GetProcessHeap(), 0, bufs[1].pvBuffer );
        return status;
    }
    *mic = bufs[1].pvBuffer;
    *mic_len = bufs[1].cbBuffer;
    ctx->mic_sent = TRUE;
    return SEC_E_OK;
}

static SECURITY_STATUS verify_mic( struct nego_ctx *ctx, const BYTE *mic, ULONG mic_len )
{
    const SecurityFunctionTableW *table = get_table( ctx->mech );
    SecBuffer bufs[2];
    SecBufferDesc desc;
    SECURITY_STATUS status;
    ULONG qop = 0;

    bufs[0].BufferType = SECBUFFER_DATA;
    bufs[0].cbBuffer = ctx->mech_list_len;
    bufs[0].pvBuffer = ctx->mech_list;
    bufs[1].BufferType = SECBUFFER_TOKEN;
    bufs[1].cbBuffer = mic_len;
    if (!(bufs[1].pvBuffer = HeapAlloc( GetProcessHeap(), 0, max(mic_len, 1) ))) return SEC_E_INSUFFICIENT_MEMORY;
    memcpy( bufs[1].pvBuffer, mic, mic_len );
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 2;
    desc.pBuffers = bufs;
    status = table->VerifySignature( &ctx->inner, &desc, 0, &qop );
    HeapFree( GetProcessHeap(), 0, bufs[1].pvBuffer );
    if (status != SEC_E_OK)
    {
        WARN( "mechListMIC verification failed: %08lx\n", status );
        return SEC_E_MESSAGE_ALTERED;
    }
    ctx->mic_checked = TRUE;
    return SEC_E_OK;
}

/* Verifies the peer's MIC and makes ours as needed, leaving no trace in NTLM's state */
static SECURITY_STATUS process_mics( struct nego_ctx *ctx, const BYTE *peer_mic, ULONG peer_mic_len,
                                     BOOL want_mic, BYTE **mic, ULONG *mic_len )
{
    struct ntlm_crypt_state state;
    SECURITY_STATUS status = SEC_E_OK;

    *mic = NULL;
    *mic_len = 0;
    ntlm_save_crypt( ctx, &state );
    if (peer_mic && !ctx->mic_checked)
        status = verify_mic( ctx, peer_mic, peer_mic_len );
    if (status == SEC_E_OK && want_mic && !ctx->mic_sent)
        status = make_mic( ctx, mic, mic_len );
    ntlm_restore_crypt( ctx, &state );
    return status;
}

/* Hands an output token to the caller */
static SECURITY_STATUS put_output( SecBufferDesc *pOutput, ULONG req, BYTE *token, ULONG len, ULONG *attrs,
                                   BOOL accept )
{
    SecBuffer *out = NULL;
    ULONG i;

    if (pOutput)
        for (i = 0; i < pOutput->cBuffers; i++)
            if ((pOutput->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_TOKEN)
            {
                out = &pOutput->pBuffers[i];
                break;
            }
    if (!out) return len ? SEC_E_BUFFER_TOO_SMALL : SEC_E_OK;

    if (req & ISC_REQ_ALLOCATE_MEMORY)
    {
        out->pvBuffer = NULL;
        if (len && !(out->pvBuffer = HeapAlloc( GetProcessHeap(), 0, len ))) return SEC_E_INSUFFICIENT_MEMORY;
        *attrs |= accept ? ASC_RET_ALLOCATED_MEMORY : ISC_RET_ALLOCATED_MEMORY;
    }
    else if (len > out->cbBuffer || (len && !out->pvBuffer))
        return SEC_E_BUFFER_TOO_SMALL;
    if (len) memcpy( out->pvBuffer, token, len );
    out->cbBuffer = len;
    return SEC_E_OK;
}

static const BYTE *get_input_token( const SecBufferDesc *desc, ULONG *len )
{
    ULONG i;
    if (!desc) return NULL;
    for (i = 0; i < desc->cBuffers; i++)
        if ((desc->pBuffers[i].BufferType & ~SECBUFFER_ATTRMASK) == SECBUFFER_TOKEN)
        {
            *len = desc->pBuffers[i].cbBuffer;
            return desc->pBuffers[i].pvBuffer;
        }
    return NULL;
}

/* Ends a call; *token is consumed */
static SECURITY_STATUS finish_call( struct nego_ctx *ctx, CtxtHandle *phNewContext, SecBufferDesc *pOutput,
                                    ULONG req, BYTE *token, ULONG len, ULONG *pfContextAttr,
                                    SECURITY_STATUS status, BOOL accept )
{
    ULONG attrs = ctx->attrs;
    SECURITY_STATUS ret = put_output( pOutput, req, token, len, &attrs, accept );

    HeapFree( GetProcessHeap(), 0, token );
    if (ret != SEC_E_OK) return ret;
    phNewContext->dwLower = (ULONG_PTR)ctx;
    phNewContext->dwUpper = 0;
    if (pfContextAttr) *pfContextAttr = attrs;
    if (status == SEC_E_OK) ctx->complete = TRUE;
    return status;
}

/***********************************************************************
 *              InitializeSecurityContextW
 */
static SECURITY_STATUS SEC_ENTRY nego_InitializeSecurityContextW(
    PCredHandle phCredential, PCtxtHandle phContext, SEC_WCHAR *pszTargetName,
    ULONG fContextReq, ULONG Reserved1, ULONG TargetDataRep,
    PSecBufferDesc pInput, ULONG Reserved2, PCtxtHandle phNewContext,
    PSecBufferDesc pOutput, ULONG *pfContextAttr, PTimeStamp ptsExpiry )
{
    struct nego_ctx *ctx = get_ctx( phContext );
    BYTE *inner_tok = NULL, *mic = NULL, *out = NULL;
    ULONG inner_len = 0, mic_len = 0, out_len = 0, in_len = 0;
    const BYTE *in;
    struct neg_token tok;
    SECURITY_STATUS status;

    TRACE("%p, %p, %s, 0x%08lx, %lu, %lu, %p, %lu, %p, %p, %p, %p\n",
          phCredential, phContext, debugstr_w(pszTargetName), fContextReq,
          Reserved1, TargetDataRep, pInput, Reserved2, phNewContext, pOutput,
          pfContextAttr, ptsExpiry);

    if (!phNewContext) return SEC_E_INVALID_HANDLE;

    if (!ctx)
    {
        struct nego_cred *cred = phCredential ? (struct nego_cred *)phCredential->dwLower : NULL;
        BYTE list[2 + sizeof(oid_ms_krb5) + sizeof(oid_krb5) + sizeof(oid_ntlm)], *p = list + 2;

        if (!cred) return SEC_E_INVALID_HANDLE;
        if (!(cred->use & SECPKG_CRED_OUTBOUND)) return SEC_E_NO_CREDENTIALS;
        if (!(ctx = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx) )))
            return SEC_E_INSUFFICIENT_MEMORY;
        ctx->cred = cred;
        ctx->mech_first = TRUE;

        /* Kerberos needs a target name (an SPN) */
        status = SEC_E_NO_CREDENTIALS;
        if (pszTargetName && *pszTargetName && acquire_kerberos( cred ))
        {
            ctx->mech = MECH_KERBEROS;
            status = inner_step( ctx, FALSE, pszTargetName, fContextReq | ISC_REQ_MUTUAL_AUTH, pInput,
                                 NULL, 0, &inner_tok, &inner_len, ptsExpiry );
            if (status != SEC_I_CONTINUE_NEEDED && status != SEC_E_OK)
            {
                if (ctx->have_inner) get_table( MECH_KERBEROS )->DeleteSecurityContext( &ctx->inner );
                ctx->have_inner = FALSE;
                ctx->inner_done = FALSE;
            }
            else
            {
                memcpy( p, oid_ms_krb5, sizeof(oid_ms_krb5) );
                p += sizeof(oid_ms_krb5);
                memcpy( p, oid_krb5, sizeof(oid_krb5) );
                p += sizeof(oid_krb5);
                ctx->mech_oid = oid_ms_krb5;
                ctx->mech_oid_len = sizeof(oid_ms_krb5);
            }
        }
        if (status != SEC_I_CONTINUE_NEEDED && status != SEC_E_OK)
        {
            if (!cred->have_ntlm)
            {
                HeapFree( GetProcessHeap(), 0, ctx );
                return status;
            }
            ctx->mech = MECH_NTLM;
            ctx->mech_oid = oid_ntlm;
            ctx->mech_oid_len = sizeof(oid_ntlm);
            status = inner_step( ctx, FALSE, pszTargetName, fContextReq, pInput, NULL, 0,
                                 &inner_tok, &inner_len, ptsExpiry );
            if (status != SEC_I_CONTINUE_NEEDED && status != SEC_E_OK)
            {
                free_ctx( ctx );
                return status;
            }
        }
        if (cred->have_ntlm)
        {
            memcpy( p, oid_ntlm, sizeof(oid_ntlm) );
            p += sizeof(oid_ntlm);
        }
        list[0] = 0x30;
        list[1] = (BYTE)(p - list - 2);
        if (!set_mech_list( ctx, list, (ULONG)(p - list) ))
        {
            HeapFree( GetProcessHeap(), 0, inner_tok );
            free_ctx( ctx );
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        out = build_neg_token_init( ctx->mech_list, ctx->mech_list_len, inner_tok, inner_len, &out_len );
        HeapFree( GetProcessHeap(), 0, inner_tok );
        if (!out)
        {
            free_ctx( ctx );
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        status = finish_call( ctx, phNewContext, pOutput, fContextReq, out, out_len, pfContextAttr,
                              SEC_I_CONTINUE_NEEDED, FALSE );
        if (status != SEC_I_CONTINUE_NEEDED) free_ctx( ctx );
        return status;
    }

    /* The acceptor's NegTokenResp */
    if (!(in = get_input_token( pInput, &in_len )) || !parse_neg_token( in, in_len, &tok ) || tok.init)
        return SEC_E_INVALID_TOKEN;
    if (tok.state == NEGSTATE_REJECT) return SEC_E_LOGON_DENIED;

    if (tok.mech)
    {
        enum nego_mech mech = mech_from_oid( tok.mech, tok.mech_len );

        if (mech == MECH_NONE) return SEC_E_INVALID_TOKEN;
        if (mech != ctx->mech)
        {
            /* The acceptor did not take our optimistic Kerberos token */
            if (mech != MECH_NTLM || !ctx->cred->have_ntlm || ctx->inner_done) return SEC_E_INVALID_TOKEN;
            if (ctx->have_inner) get_table( ctx->mech )->DeleteSecurityContext( &ctx->inner );
            ctx->have_inner = FALSE;
            ctx->mech = MECH_NTLM;
            ctx->mech_oid = oid_ntlm;
            ctx->mech_oid_len = sizeof(oid_ntlm);
            ctx->mech_first = FALSE;
            status = inner_step( ctx, FALSE, pszTargetName, fContextReq, NULL, NULL, 0,
                                 &inner_tok, &inner_len, ptsExpiry );
            if (status != SEC_I_CONTINUE_NEEDED) return FAILED(status) ? status : SEC_E_INTERNAL_ERROR;
            out = build_neg_token_resp( NEGSTATE_NONE, NULL, 0, inner_tok, inner_len, NULL, 0, &out_len );
            HeapFree( GetProcessHeap(), 0, inner_tok );
            if (!out) return SEC_E_INSUFFICIENT_MEMORY;
            return finish_call( ctx, phNewContext, pOutput, fContextReq, out, out_len, pfContextAttr,
                                SEC_I_CONTINUE_NEEDED, FALSE );
        }
    }

    status = ctx->inner_done ? SEC_E_OK : SEC_I_CONTINUE_NEEDED;
    if (tok.token && !ctx->inner_done)
    {
        status = inner_step( ctx, FALSE, pszTargetName, ctx->mech == MECH_KERBEROS ? fContextReq | ISC_REQ_MUTUAL_AUTH : fContextReq,
                             pInput, tok.token, tok.token_len, &inner_tok, &inner_len, ptsExpiry );
        if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED) return status;
    }
    else if (!tok.token && !ctx->inner_done && !tok.mic)
        return SEC_E_INVALID_TOKEN;

    if (ctx->inner_done)
    {
        /* MIC when the mechanism was not our first choice, when asked to, and
         * with NTLM always, as Windows does */
        BOOL want_mic = !ctx->mech_first || tok.state == NEGSTATE_REQUEST_MIC || tok.mic ||
                        ctx->mech == MECH_NTLM;
        if (tok.state == NEGSTATE_ACCEPT_COMPLETED && !tok.mic && !ctx->mech_first && ctx->mic_sent)
        {
            HeapFree( GetProcessHeap(), 0, inner_tok );
            return SEC_E_INVALID_TOKEN; /* a MIC was owed */
        }
        if ((status = process_mics( ctx, tok.mic, tok.mic_len, want_mic && tok.state != NEGSTATE_ACCEPT_COMPLETED,
                                    &mic, &mic_len )) != SEC_E_OK)
        {
            HeapFree( GetProcessHeap(), 0, inner_tok );
            return status;
        }
    }

    if (inner_tok || mic)
    {
        out = build_neg_token_resp( NEGSTATE_NONE, NULL, 0, inner_tok, inner_len, mic, mic_len, &out_len );
        HeapFree( GetProcessHeap(), 0, inner_tok );
        HeapFree( GetProcessHeap(), 0, mic );
        if (!out) return SEC_E_INSUFFICIENT_MEMORY;
    }
    return finish_call( ctx, phNewContext, pOutput, fContextReq, out, out_len, pfContextAttr,
                        ctx->inner_done ? SEC_E_OK : SEC_I_CONTINUE_NEEDED, FALSE );
}

/***********************************************************************
 *              InitializeSecurityContextA
 */
static SECURITY_STATUS SEC_ENTRY nego_InitializeSecurityContextA(
    PCredHandle phCredential, PCtxtHandle phContext, SEC_CHAR *pszTargetName,
    ULONG fContextReq, ULONG Reserved1, ULONG TargetDataRep,
    PSecBufferDesc pInput, ULONG Reserved2, PCtxtHandle phNewContext,
    PSecBufferDesc pOutput, ULONG *pfContextAttr, PTimeStamp ptsExpiry )
{
    SECURITY_STATUS ret;
    SEC_WCHAR *target = NULL;

    TRACE("%p, %p, %s, 0x%08lx, %lu, %lu, %p, %lu, %p, %p, %p, %p\n",
          phCredential, phContext, debugstr_a(pszTargetName), fContextReq,
          Reserved1, TargetDataRep, pInput, Reserved2, phNewContext, pOutput,
          pfContextAttr, ptsExpiry);

    if (pszTargetName)
    {
        int target_len = MultiByteToWideChar( CP_ACP, 0, pszTargetName, -1, NULL, 0 );
        target = HeapAlloc(GetProcessHeap(), 0, target_len * sizeof(SEC_WCHAR) );
        if (!target) return SEC_E_INSUFFICIENT_MEMORY;
        MultiByteToWideChar( CP_ACP, 0, pszTargetName, -1, target, target_len );
    }
    ret = nego_InitializeSecurityContextW( phCredential, phContext, target, fContextReq,
                                           Reserved1, TargetDataRep, pInput, Reserved2,
                                           phNewContext, pOutput, pfContextAttr, ptsExpiry );
    HeapFree( GetProcessHeap(), 0, target );
    return ret;
}

static BOOL is_ntlmssp( const BYTE *token, ULONG len )
{
    return len >= 8 && !memcmp( token, "NTLMSSP", 8 );
}

/***********************************************************************
 *              AcceptSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY nego_AcceptSecurityContext(
    PCredHandle phCredential, PCtxtHandle phContext, PSecBufferDesc pInput,
    ULONG fContextReq, ULONG TargetDataRep, PCtxtHandle phNewContext,
    PSecBufferDesc pOutput, ULONG *pfContextAttr, PTimeStamp ptsExpiry)
{
    struct nego_ctx *ctx = get_ctx( phContext );
    BYTE *inner_tok = NULL, *mic = NULL, *out = NULL;
    ULONG inner_len = 0, mic_len = 0, out_len = 0, in_len = 0;
    const BYTE *in;
    struct neg_token tok;
    SECURITY_STATUS status;
    int state;

    TRACE("%p, %p, %p, 0x%08lx, %lu, %p, %p, %p, %p\n", phCredential, phContext, pInput,
          fContextReq, TargetDataRep, phNewContext, pOutput, pfContextAttr, ptsExpiry);

    if (!phNewContext) return SEC_E_INVALID_HANDLE;
    if (!(in = get_input_token( pInput, &in_len )) || !in_len) return SEC_E_INVALID_TOKEN;

    if (ctx && ctx->raw)
        return ntlm_AcceptSecurityContext( &ctx->cred->ntlm, &ctx->inner, pInput, fContextReq,
                                           TargetDataRep, &ctx->inner, pOutput, pfContextAttr, ptsExpiry );

    if (!ctx)
    {
        struct nego_cred *cred = phCredential ? (struct nego_cred *)phCredential->dwLower : NULL;
        struct der list;
        const BYTE *content, *tlv;
        ULONG content_len, tlv_len, index;
        BYTE tag;

        if (!cred) return SEC_E_INVALID_HANDLE;
        if (!(cred->use & SECPKG_CRED_INBOUND)) return SEC_E_NO_CREDENTIALS;
        if (!(ctx = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ctx) )))
            return SEC_E_INSUFFICIENT_MEMORY;
        ctx->cred = cred;

        if (is_ntlmssp( in, in_len ))
        {
            /* Bare NTLMSSP, as FreeRDP sends: NTLM without SPNEGO */
            if (!cred->have_ntlm)
            {
                HeapFree( GetProcessHeap(), 0, ctx );
                return SEC_E_NO_CREDENTIALS;
            }
            ctx->raw = TRUE;
            ctx->mech = MECH_NTLM;
            status = ntlm_AcceptSecurityContext( &cred->ntlm, NULL, pInput, fContextReq, TargetDataRep,
                                                 &ctx->inner, pOutput, pfContextAttr, ptsExpiry );
            if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED &&
                status != SEC_I_COMPLETE_NEEDED && status != SEC_I_COMPLETE_AND_CONTINUE)
            {
                HeapFree( GetProcessHeap(), 0, ctx );
                return status;
            }
            ctx->have_inner = TRUE;
            phNewContext->dwLower = (ULONG_PTR)ctx;
            phNewContext->dwUpper = 0;
            return status;
        }

        if (!parse_neg_token( in, in_len, &tok ) || !tok.init || !tok.mech_list ||
            !set_mech_list( ctx, tok.mech_list, tok.mech_list_len ))
        {
            HeapFree( GetProcessHeap(), 0, ctx );
            return SEC_E_INVALID_TOKEN;
        }

        /* the first of the initiator's mechanisms that we have */
        if (!der_enter( tok.mech_list, tok.mech_list_len, 0x30, &list ))
        {
            free_ctx( ctx );
            return SEC_E_INVALID_TOKEN;
        }
        for (index = 0; list.p < list.end; index++)
        {
            enum nego_mech mech;

            if (!der_next( &list, &tag, &content, &content_len, &tlv, &tlv_len ) || tag != 0x06)
            {
                free_ctx( ctx );
                return SEC_E_INVALID_TOKEN;
            }
            mech = mech_from_oid( tlv, tlv_len );
            if ((mech == MECH_KERBEROS && cred->have_krb) || (mech == MECH_NTLM && cred->have_ntlm))
            {
                ctx->mech = mech;
                ctx->mech_oid = tlv; /* answered with the initiator's own OID */
                ctx->mech_oid_len = tlv_len;
                ctx->mech_first = (index == 0);
                break;
            }
        }
        if (ctx->mech == MECH_NONE)
        {
            free_ctx( ctx );
            return SEC_E_LOGON_DENIED;
        }
        /* mech_oid must outlive the input */
        ctx->mech_oid = ctx->mech_list + (ctx->mech_oid - tok.mech_list);

        if (ctx->mech_first && tok.token)
        {
            status = inner_step( ctx, TRUE, NULL, fContextReq, pInput, tok.token, tok.token_len,
                                 &inner_tok, &inner_len, ptsExpiry );
            if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED)
            {
                free_ctx( ctx );
                return status;
            }
            state = status == SEC_E_OK ? NEGSTATE_ACCEPT_COMPLETED : NEGSTATE_ACCEPT_INCOMPLETE;
            if (status == SEC_E_OK && tok.mic)
            {
                /* a MIC in the first token: verify it, answer with ours */
                status = process_mics( ctx, tok.mic, tok.mic_len, TRUE, &mic, &mic_len );
                if (status != SEC_E_OK)
                {
                    HeapFree( GetProcessHeap(), 0, inner_tok );
                    free_ctx( ctx );
                    return status;
                }
            }
        }
        else
        {
            /* the optimistic token is not for the mechanism we chose */
            state = ctx->mech_first ? NEGSTATE_ACCEPT_INCOMPLETE : NEGSTATE_REQUEST_MIC;
        }

        out = build_neg_token_resp( state, ctx->mech_oid, ctx->mech_oid_len, inner_tok, inner_len,
                                    mic, mic_len, &out_len );
        HeapFree( GetProcessHeap(), 0, inner_tok );
        HeapFree( GetProcessHeap(), 0, mic );
        if (!out)
        {
            free_ctx( ctx );
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        status = finish_call( ctx, phNewContext, pOutput, fContextReq, out, out_len, pfContextAttr,
                              ctx->inner_done ? SEC_E_OK : SEC_I_CONTINUE_NEEDED, TRUE );
        if (FAILED(status)) free_ctx( ctx );
        return status;
    }

    /* The initiator's NegTokenResp */
    if (!parse_neg_token( in, in_len, &tok ) || tok.init) return SEC_E_INVALID_TOKEN;
    if (tok.state == NEGSTATE_REJECT) return SEC_E_LOGON_DENIED;
    if (ctx->complete) return SEC_E_OK;

    if (tok.token && !ctx->inner_done)
    {
        status = inner_step( ctx, TRUE, NULL, fContextReq, pInput, tok.token, tok.token_len,
                             &inner_tok, &inner_len, ptsExpiry );
        if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED) return status;
    }
    else if (!ctx->inner_done)
        return SEC_E_INVALID_TOKEN;

    state = NEGSTATE_ACCEPT_INCOMPLETE;
    if (ctx->inner_done)
    {
        /* MS-SPNG: the MIC is required when the initiator's first choice was not taken */
        if (!ctx->mech_first && !tok.mic)
        {
            HeapFree( GetProcessHeap(), 0, inner_tok );
            return SEC_E_INVALID_TOKEN;
        }
        status = process_mics( ctx, tok.mic, tok.mic_len, tok.mic || !ctx->mech_first, &mic, &mic_len );
        if (status != SEC_E_OK)
        {
            HeapFree( GetProcessHeap(), 0, inner_tok );
            return status;
        }
        state = NEGSTATE_ACCEPT_COMPLETED;
    }

    out = build_neg_token_resp( state, NULL, 0, inner_tok, inner_len, mic, mic_len, &out_len );
    HeapFree( GetProcessHeap(), 0, inner_tok );
    HeapFree( GetProcessHeap(), 0, mic );
    if (!out) return SEC_E_INSUFFICIENT_MEMORY;
    return finish_call( ctx, phNewContext, pOutput, fContextReq, out, out_len, pfContextAttr,
                        ctx->inner_done ? SEC_E_OK : SEC_I_CONTINUE_NEEDED, TRUE );
}

/***********************************************************************
 *              CompleteAuthToken
 */
static SECURITY_STATUS SEC_ENTRY nego_CompleteAuthToken(PCtxtHandle phContext,
 PSecBufferDesc pToken)
{
    TRACE("%p %p\n", phContext, pToken);
    if (!get_ctx( phContext )) return SEC_E_INVALID_HANDLE;
    return SEC_E_OK;
}

/***********************************************************************
 *              DeleteSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY nego_DeleteSecurityContext(PCtxtHandle phContext)
{
    struct nego_ctx *ctx = get_ctx( phContext );

    TRACE("%p\n", phContext);
    if (!ctx) return SEC_E_INVALID_HANDLE;
    free_ctx( ctx );
    phContext->dwLower = phContext->dwUpper = 0;
    return SEC_E_OK;
}

/***********************************************************************
 *              ApplyControlToken
 */
static SECURITY_STATUS SEC_ENTRY nego_ApplyControlToken(PCtxtHandle phContext,
 PSecBufferDesc pInput)
{
    FIXME("%p %p\n", phContext, pInput);
    return SEC_E_UNSUPPORTED_FUNCTION;
}

/* The selected package's context */
static const SecurityFunctionTableW *inner_ctx( PCtxtHandle phContext, CtxtHandle **inner )
{
    struct nego_ctx *ctx = get_ctx( phContext );
    if (!ctx || !ctx->have_inner) return NULL;
    *inner = &ctx->inner;
    return get_table( ctx->mech );
}

static SECURITY_STATUS copy_package_info( enum nego_mech mech, BOOL unicode, void **ret )
{
    const SecPkgInfoW *info = get_package_info( mech );
    ULONG name_len, comment_len;

    if (!info) return SEC_E_INTERNAL_ERROR;
    if (unicode)
    {
        SecPkgInfoW *copy;
        name_len = (lstrlenW( info->Name ) + 1) * sizeof(WCHAR);
        comment_len = info->Comment ? (lstrlenW( info->Comment ) + 1) * sizeof(WCHAR) : 0;
        if (!(copy = HeapAlloc( GetProcessHeap(), 0, sizeof(*copy) + name_len + comment_len )))
            return SEC_E_INSUFFICIENT_MEMORY;
        *copy = *info;
        copy->Name = (WCHAR *)(copy + 1);
        memcpy( copy->Name, info->Name, name_len );
        copy->Comment = comment_len ? (WCHAR *)((BYTE *)copy->Name + name_len) : NULL;
        if (comment_len) memcpy( copy->Comment, info->Comment, comment_len );
        *ret = copy;
    }
    else
    {
        SecPkgInfoA *copy;
        name_len = WideCharToMultiByte( CP_ACP, 0, info->Name, -1, NULL, 0, NULL, NULL );
        comment_len = info->Comment ? WideCharToMultiByte( CP_ACP, 0, info->Comment, -1, NULL, 0, NULL, NULL ) : 0;
        if (!(copy = HeapAlloc( GetProcessHeap(), 0, sizeof(*copy) + name_len + comment_len )))
            return SEC_E_INSUFFICIENT_MEMORY;
        copy->fCapabilities = info->fCapabilities;
        copy->wVersion = info->wVersion;
        copy->wRPCID = info->wRPCID;
        copy->cbMaxToken = info->cbMaxToken;
        copy->Name = (char *)(copy + 1);
        WideCharToMultiByte( CP_ACP, 0, info->Name, -1, copy->Name, name_len, NULL, NULL );
        copy->Comment = comment_len ? copy->Name + name_len : NULL;
        if (comment_len) WideCharToMultiByte( CP_ACP, 0, info->Comment, -1, copy->Comment, comment_len, NULL, NULL );
        *ret = copy;
    }
    return SEC_E_OK;
}

static SECURITY_STATUS query_context_attributes( PCtxtHandle phContext, ULONG ulAttribute, void *pBuffer,
                                                 BOOL unicode )
{
    struct nego_ctx *ctx = get_ctx( phContext );
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    if (!ctx) return SEC_E_INVALID_HANDLE;
    switch (ulAttribute)
    {
    case SECPKG_ATTR_NEGOTIATION_INFO:
    {
        SecPkgContext_NegotiationInfoW *info = pBuffer;
        SECURITY_STATUS status = copy_package_info( ctx->mech, unicode, (void **)&info->PackageInfo );
        if (status == SEC_E_OK)
            info->NegotiationState = ctx->complete ? SECPKG_NEGOTIATION_COMPLETE : SECPKG_NEGOTIATION_IN_PROGRESS;
        return status;
    }
    case SECPKG_ATTR_PACKAGE_INFO:
        return copy_package_info( ctx->mech, unicode, (void **)&((SecPkgContext_PackageInfoW *)pBuffer)->PackageInfo );
    default:
        if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
        if (unicode) return table->QueryContextAttributesW( inner, ulAttribute, pBuffer );
        return ctx->mech == MECH_NTLM ? ntlm_QueryContextAttributesA( inner, ulAttribute, pBuffer )
                                      : SECUR32_findPackageW( L"Kerberos" )->provider->fnTableA.QueryContextAttributesA( inner, ulAttribute, pBuffer );
    }
}

/***********************************************************************
 *              QueryContextAttributesW
 */
static SECURITY_STATUS SEC_ENTRY nego_QueryContextAttributesW(
    PCtxtHandle phContext, ULONG ulAttribute, void *pBuffer)
{
    TRACE("%p, %lu, %p\n", phContext, ulAttribute, pBuffer);
    return query_context_attributes( phContext, ulAttribute, pBuffer, TRUE );
}

/***********************************************************************
 *              QueryContextAttributesA
 */
static SECURITY_STATUS SEC_ENTRY nego_QueryContextAttributesA(PCtxtHandle phContext,
 ULONG ulAttribute, void *pBuffer)
{
    TRACE("%p, %lu, %p\n", phContext, ulAttribute, pBuffer);
    return query_context_attributes( phContext, ulAttribute, pBuffer, FALSE );
}

/***********************************************************************
 *              ImpersonateSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY nego_ImpersonateSecurityContext(PCtxtHandle phContext)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p\n", phContext);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    if (!table->ImpersonateSecurityContext) return SEC_E_UNSUPPORTED_FUNCTION;
    return table->ImpersonateSecurityContext( inner );
}

/***********************************************************************
 *              RevertSecurityContext
 */
static SECURITY_STATUS SEC_ENTRY nego_RevertSecurityContext(PCtxtHandle phContext)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p\n", phContext);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    if (!table->RevertSecurityContext) return SEC_E_UNSUPPORTED_FUNCTION;
    return table->RevertSecurityContext( inner );
}

/***********************************************************************
 *              QuerySecurityContextToken
 */
static SECURITY_STATUS SEC_ENTRY nego_QuerySecurityContextToken(PCtxtHandle phContext, HANDLE *phToken)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p %p\n", phContext, phToken);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    if (!table->QuerySecurityContextToken) return SEC_E_UNSUPPORTED_FUNCTION;
    return table->QuerySecurityContextToken( inner, phToken );
}

/***********************************************************************
 *              MakeSignature
 */
static SECURITY_STATUS SEC_ENTRY nego_MakeSignature(PCtxtHandle phContext,
    ULONG fQOP, PSecBufferDesc pMessage, ULONG MessageSeqNo)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p, 0x%08lx, %p, %lu\n", phContext, fQOP, pMessage, MessageSeqNo);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    return table->MakeSignature( inner, fQOP, pMessage, MessageSeqNo );
}

/***********************************************************************
 *              VerifySignature
 */
static SECURITY_STATUS SEC_ENTRY nego_VerifySignature(PCtxtHandle phContext,
    PSecBufferDesc pMessage, ULONG MessageSeqNo, PULONG pfQOP)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p, %p, %lu, %p\n", phContext, pMessage, MessageSeqNo, pfQOP);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    return table->VerifySignature( inner, pMessage, MessageSeqNo, pfQOP );
}

/***********************************************************************
 *             FreeCredentialsHandle
 */
static SECURITY_STATUS SEC_ENTRY nego_FreeCredentialsHandle(PCredHandle phCredential)
{
    struct nego_cred *cred;

    TRACE("%p\n", phCredential);
    if (!phCredential || !(cred = (struct nego_cred *)phCredential->dwLower)) return SEC_E_INVALID_HANDLE;
    free_cred( cred );
    phCredential->dwLower = phCredential->dwUpper = 0;
    return SEC_E_OK;
}

/***********************************************************************
 *             EncryptMessage
 */
static SECURITY_STATUS SEC_ENTRY nego_EncryptMessage(PCtxtHandle phContext,
    ULONG fQOP, PSecBufferDesc pMessage, ULONG MessageSeqNo)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p, 0x%08lx, %p, %lu\n", phContext, fQOP, pMessage, MessageSeqNo);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    return table->EncryptMessage( inner, fQOP, pMessage, MessageSeqNo );
}

/***********************************************************************
 *             DecryptMessage
 */
static SECURITY_STATUS SEC_ENTRY nego_DecryptMessage(PCtxtHandle phContext,
    PSecBufferDesc pMessage, ULONG MessageSeqNo, PULONG pfQOP)
{
    const SecurityFunctionTableW *table;
    CtxtHandle *inner;

    TRACE("%p, %p, %lu, %p\n", phContext, pMessage, MessageSeqNo, pfQOP);
    if (!(table = inner_ctx( phContext, &inner ))) return SEC_E_INVALID_HANDLE;
    return table->DecryptMessage( inner, pMessage, MessageSeqNo, pfQOP );
}

static const SecurityFunctionTableA negoTableA = {
    1,
    NULL,                               /* EnumerateSecurityPackagesA */
    nego_QueryCredentialsAttributesA,   /* QueryCredentialsAttributesA */
    nego_AcquireCredentialsHandleA,     /* AcquireCredentialsHandleA */
    nego_FreeCredentialsHandle,         /* FreeCredentialsHandle */
    NULL,                               /* Reserved2 */
    nego_InitializeSecurityContextA,    /* InitializeSecurityContextA */
    nego_AcceptSecurityContext,         /* AcceptSecurityContext */
    nego_CompleteAuthToken,             /* CompleteAuthToken */
    nego_DeleteSecurityContext,         /* DeleteSecurityContext */
    nego_ApplyControlToken,             /* ApplyControlToken */
    nego_QueryContextAttributesA,       /* QueryContextAttributesA */
    nego_ImpersonateSecurityContext,    /* ImpersonateSecurityContext */
    nego_RevertSecurityContext,         /* RevertSecurityContext */
    nego_MakeSignature,                 /* MakeSignature */
    nego_VerifySignature,               /* VerifySignature */
    FreeContextBuffer,                  /* FreeContextBuffer */
    NULL,   /* QuerySecurityPackageInfoA */
    NULL,   /* Reserved3 */
    NULL,   /* Reserved4 */
    NULL,   /* ExportSecurityContext */
    NULL,   /* ImportSecurityContextA */
    NULL,   /* AddCredentialsA */
    NULL,   /* Reserved8 */
    nego_QuerySecurityContextToken,     /* QuerySecurityContextToken */
    nego_EncryptMessage,                /* EncryptMessage */
    nego_DecryptMessage,                /* DecryptMessage */
    NULL,   /* SetContextAttributesA */
};

static const SecurityFunctionTableW negoTableW = {
    1,
    NULL,                               /* EnumerateSecurityPackagesW */
    nego_QueryCredentialsAttributesW,   /* QueryCredentialsAttributesW */
    nego_AcquireCredentialsHandleW,     /* AcquireCredentialsHandleW */
    nego_FreeCredentialsHandle,         /* FreeCredentialsHandle */
    NULL,                               /* Reserved2 */
    nego_InitializeSecurityContextW,    /* InitializeSecurityContextW */
    nego_AcceptSecurityContext,         /* AcceptSecurityContext */
    nego_CompleteAuthToken,             /* CompleteAuthToken */
    nego_DeleteSecurityContext,         /* DeleteSecurityContext */
    nego_ApplyControlToken,             /* ApplyControlToken */
    nego_QueryContextAttributesW,       /* QueryContextAttributesW */
    nego_ImpersonateSecurityContext,    /* ImpersonateSecurityContext */
    nego_RevertSecurityContext,         /* RevertSecurityContext */
    nego_MakeSignature,                 /* MakeSignature */
    nego_VerifySignature,               /* VerifySignature */
    FreeContextBuffer,                  /* FreeContextBuffer */
    NULL,   /* QuerySecurityPackageInfoW */
    NULL,   /* Reserved3 */
    NULL,   /* Reserved4 */
    NULL,   /* ExportSecurityContext */
    NULL,   /* ImportSecurityContextW */
    NULL,   /* AddCredentialsW */
    NULL,   /* Reserved8 */
    nego_QuerySecurityContextToken,     /* QuerySecurityContextToken */
    nego_EncryptMessage,                /* EncryptMessage */
    nego_DecryptMessage,                /* DecryptMessage */
    NULL,   /* SetContextAttributesW */
};

static WCHAR nego_name_W[] = {'N','e','g','o','t','i','a','t','e',0};
static char nego_name_A[] = "Negotiate";

static WCHAR negotiate_comment_W[] =
    {'M','i','c','r','o','s','o','f','t',' ','P','a','c','k','a','g','e',' ',
     'N','e','g','o','t','i','a','t','o','r',0};
static CHAR negotiate_comment_A[] = "Microsoft Package Negotiator";

#define CAPS ( \
    SECPKG_FLAG_INTEGRITY  | \
    SECPKG_FLAG_PRIVACY    | \
    SECPKG_FLAG_CONNECTION | \
    SECPKG_FLAG_MULTI_REQUIRED | \
    SECPKG_FLAG_EXTENDED_ERROR | \
    SECPKG_FLAG_IMPERSONATION  | \
    SECPKG_FLAG_ACCEPT_WIN32_NAME | \
    SECPKG_FLAG_NEGOTIABLE        | \
    SECPKG_FLAG_GSS_COMPATIBLE    | \
    SECPKG_FLAG_LOGON             | \
    SECPKG_FLAG_RESTRICTED_TOKENS )

void SECUR32_initNegotiateSP(void)
{
    SecureProvider *provider = SECUR32_addProvider(&negoTableA, &negoTableW, NULL);

    const SecPkgInfoW infoW = {CAPS, 1, RPC_C_AUTHN_GSS_NEGOTIATE, NEGO_MAX_TOKEN,
                               nego_name_W, negotiate_comment_W};
    const SecPkgInfoA infoA = {CAPS, 1, RPC_C_AUTHN_GSS_NEGOTIATE, NEGO_MAX_TOKEN,
                               nego_name_A, negotiate_comment_A};
    SECUR32_addPackages(provider, 1L, &infoA, &infoW);
}
