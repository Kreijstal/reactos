/*
 * Unix interface for libkrb5/libgssapi_krb5
 *
 * Copyright 2017 Dmitry Timoshkov
 * Copyright 2017 George Popoff
 * Copyright 2008 Robert Shearman for CodeWeavers
 * Copyright 2017,2021 Hans Leidekker for CodeWeavers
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

/* ReactOS: MIT krb5 is linked into kerberos.dll, the "Unix" calls are
 * plain function calls inside lsass */

#include "kerberos.h"

#include <stdio.h>
#include <krb5/krb5.h>
#include <gssapi/gssapi.h>
#include <gssapi/gssapi_ext.h>
#include <gssapi/gssapi_krb5.h>

#include "wine/debug.h"
#include "unixlib.h"

WINE_DEFAULT_DEBUG_CHANNEL(kerberos);

static NTSTATUS krb5_error_to_status( krb5_error_code err )
{
    switch (err)
    {
    case 0:  return STATUS_SUCCESS;
    /* ReactOS: what Windows' Kerberos package returns for these */
    case KRB5KDC_ERR_PREAUTH_FAILED:
    case KRB5KRB_AP_ERR_BAD_INTEGRITY:
    case KRB5KDC_ERR_C_PRINCIPAL_UNKNOWN:
    case KRB5_PREAUTH_FAILED:
        return SEC_E_LOGON_DENIED;
    case KRB5KDC_ERR_KEY_EXP:
        return STATUS_PASSWORD_EXPIRED;
    case KRB5KDC_ERR_CLIENT_REVOKED:
        return STATUS_ACCOUNT_DISABLED;
    case KRB5KDC_ERR_S_PRINCIPAL_UNKNOWN:
        return SEC_E_TARGET_UNKNOWN;
    case KRB5_KDC_UNREACH:
    case KRB5_REALM_UNKNOWN:
    case KRB5_REALM_CANT_RESOLVE:
    case KRB5_CONFIG_NODEFREALM:
        return SEC_E_NO_AUTHENTICATING_AUTHORITY;
    case KRB5KRB_AP_ERR_SKEW:
        return SEC_E_TIME_SKEW;
    case KRB5_FCC_NOFILE:
    case KRB5_CC_NOTFOUND:
    case KRB5_CC_END:
        return SEC_E_NO_CREDENTIALS;
    case KRB5KDC_ERR_ETYPE_NOSUPP:
    case KRB5_BAD_ENCTYPE:
        return SEC_E_ETYPE_NOT_SUPP;
    case KRB5KRB_AP_ERR_TKT_EXPIRED:
        return SEC_E_CONTEXT_EXPIRED;
    case KRB5KRB_AP_ERR_NOKEY:
    case KRB5KRB_AP_ERR_BADKEYVER:
    case KRB5KRB_AP_ERR_MODIFIED:
        return SEC_E_DECRYPT_FAILURE;
    default:
        TRACE( "krb5 error %d\n", err );
        return SEC_E_INTERNAL_ERROR;
    }
}

struct ticket_list
{
    ULONG count;
    ULONG allocated;
    KERB_TICKET_CACHE_INFO_EX *tickets;
};

static void utf8_to_wstr( UNICODE_STRING *strW, const char *src )
{
    ULONG dstlen, srclen = strlen( src ) + 1;

    strW->Buffer = malloc( srclen * sizeof(WCHAR) );
    dstlen = MultiByteToWideChar( CP_UTF8, 0, src, srclen, strW->Buffer, srclen ) * sizeof(WCHAR);
    strW->MaximumLength = dstlen;
    strW->Length = dstlen - sizeof(WCHAR);
}

static void principal_to_name_and_realm(char *name_with_realm, char **name, char **realm)
{
    char* separator;

    separator = strchr( name_with_realm, '@' );
    if (!separator)
    {
        ERR( "got a name without a @\n" );
        *name = name_with_realm;
        *realm = *name + strlen(*name); /* point it to a null byte */
        return;
    }

    *separator = '\0';
    *name = name_with_realm;
    *realm = separator + 1; /* character after a @ */
    TRACE( "name: %s, realm: %s\n", debugstr_a(*name), debugstr_a(*realm) );
}

static NTSTATUS copy_tickets_from_cache( krb5_context ctx, krb5_ccache cache, struct ticket_list *list )
{
    NTSTATUS status;
    krb5_cc_cursor cursor;
    krb5_error_code err;
    krb5_creds creds;
    krb5_ticket *ticket;
    char *server_name_with_realm, *server_name, *server_realm;
    char *client_name_with_realm, *client_name, *client_realm;

    if ((err = krb5_cc_start_seq_get( ctx, cache, &cursor ))) return krb5_error_to_status( err );
    for (;;)
    {
        if ((err = krb5_cc_next_cred( ctx, cache, &cursor, &creds )))
        {
            if (err == KRB5_CC_END)
                status = STATUS_SUCCESS;
            else
                status = krb5_error_to_status( err );
            break;
        }

        if (krb5_is_config_principal( ctx, creds.server ))
        {
            krb5_free_cred_contents( ctx, &creds );
            continue;
        }

        if (list->count == list->allocated)
        {
            ULONG new_allocated = max( 16, list->allocated * 2 );
            KERB_TICKET_CACHE_INFO_EX *new_tickets = realloc( list->tickets, sizeof(*new_tickets) * new_allocated );
            if (!new_tickets)
            {
                krb5_free_cred_contents( ctx, &creds );
                status = STATUS_NO_MEMORY;
                break;
            }
            list->tickets = new_tickets;
            list->allocated = new_allocated;
        }

        if ((err = krb5_unparse_name_flags( ctx, creds.server, 0, &server_name_with_realm )))
        {
            krb5_free_cred_contents( ctx, &creds );
            status = krb5_error_to_status( err );
            break;
        }
        TRACE( "server_name_with_realm: %s\n", debugstr_a(server_name_with_realm) );

        principal_to_name_and_realm( server_name_with_realm, &server_name, &server_realm );

        utf8_to_wstr( &list->tickets[list->count].ServerName, server_name );
        utf8_to_wstr( &list->tickets[list->count].ServerRealm, server_realm );

        if ((err = krb5_unparse_name_flags( ctx, creds.client, 0, &client_name_with_realm )))
        {
            krb5_free_cred_contents( ctx, &creds );
            status = krb5_error_to_status( err );
            break;
        }
        TRACE( "client_name_with_realm: %s\n", debugstr_a(client_name_with_realm) );

        principal_to_name_and_realm( client_name_with_realm, &client_name, &client_realm );

        utf8_to_wstr( &list->tickets[list->count].ClientName, client_name );
        utf8_to_wstr( &list->tickets[list->count].ClientRealm, client_realm );

        if (!creds.times.starttime) creds.times.starttime = creds.times.authtime;

        /* TODO: if krb5_is_config_principal = true */

        /* note: store times as seconds, they will be converted to NT timestamps on the PE side */
        list->tickets[list->count].StartTime.QuadPart = creds.times.starttime;
        list->tickets[list->count].EndTime.QuadPart   = creds.times.endtime;
        list->tickets[list->count].RenewTime.QuadPart = creds.times.renew_till;
        list->tickets[list->count].TicketFlags        = creds.ticket_flags;

        err = krb5_decode_ticket( &creds.ticket, &ticket );
        krb5_free_unparsed_name( ctx, server_name_with_realm );
        krb5_free_unparsed_name( ctx, client_name_with_realm );
        krb5_free_cred_contents( ctx, &creds );
        if (err)
        {
            status = krb5_error_to_status( err );
            break;
        }

        list->tickets[list->count].EncryptionType = ticket->enc_part.enctype;
        krb5_free_ticket( ctx, ticket );
        list->count++;
    }

    krb5_cc_end_seq_get( ctx, cache, &cursor );
    return status;
}

static NTSTATUS copy_tickets_to_client( struct ticket_list *list, KERB_QUERY_TKT_CACHE_EX_RESPONSE *resp,
                                        ULONG *out_size )
{
    char *client_str;
    ULONG i, size = offsetof( KERB_QUERY_TKT_CACHE_EX_RESPONSE, Tickets[list->count] );

    for (i = 0; i < list->count; i++)
    {
        size += list->tickets[i].ClientRealm.MaximumLength;
        size += list->tickets[i].ClientName.MaximumLength;
        size += list->tickets[i].ServerRealm.MaximumLength;
        size += list->tickets[i].ServerName.MaximumLength;
    }
    if (!resp || size > *out_size)
    {
        *out_size = size;
        return STATUS_BUFFER_TOO_SMALL;
    }
    *out_size = size;

    resp->MessageType = KerbQueryTicketCacheMessage;
    resp->CountOfTickets = list->count;
    memcpy( resp->Tickets, list->tickets, list->count * sizeof(list->tickets[0]) );
    client_str = (char *)&resp->Tickets[list->count];

    for (i = 0; i < list->count; i++)
    {
        resp->Tickets[i].ClientRealm.Buffer = (WCHAR *)client_str;
        memcpy( client_str, list->tickets[i].ClientRealm.Buffer, list->tickets[i].ClientRealm.MaximumLength );
        client_str += list->tickets[i].ClientRealm.MaximumLength;
        resp->Tickets[i].ClientName.Buffer = (WCHAR *)client_str;
        memcpy( client_str, list->tickets[i].ClientName.Buffer, list->tickets[i].ClientName.MaximumLength );
        client_str += list->tickets[i].ClientName.MaximumLength;
        resp->Tickets[i].ServerRealm.Buffer = (WCHAR *)client_str;
        memcpy( client_str, list->tickets[i].ServerRealm.Buffer, list->tickets[i].ServerRealm.MaximumLength );
        client_str += list->tickets[i].ServerRealm.MaximumLength;
        resp->Tickets[i].ServerName.Buffer = (WCHAR *)client_str;
        memcpy( client_str, list->tickets[i].ServerName.Buffer, list->tickets[i].ServerName.MaximumLength );
        client_str += list->tickets[i].ServerName.MaximumLength;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS kerberos_fill_ticket_list( struct ticket_list *list )
{
    NTSTATUS status = STATUS_SUCCESS;
    krb5_error_code err;
    krb5_context ctx;
    krb5_ccache cache;
    krb5_principal princ;

    /* ReactOS: every MEMORY ccache in lsass belongs to some logon session;
     * list only the caller's (the default one) */
    if ((err = krb5_init_context( &ctx ))) return krb5_error_to_status( err );
    if ((err = krb5_cc_default( ctx, &cache )))
    {
        status = krb5_error_to_status( err );
        goto done;
    }
    if (!krb5_cc_get_principal( ctx, cache, &princ ))
    {
        krb5_free_principal( ctx, princ );
        status = copy_tickets_from_cache( ctx, cache, list );
    }
    krb5_cc_close( ctx, cache );

done:
    krb5_free_context( ctx );

    return status;
}

static void free_tickets_in_list( struct ticket_list *list )
{
    ULONG i;

    for (i = 0; i < list->count; i++)
    {
        free( list->tickets[i].ClientRealm.Buffer );
        free( list->tickets[i].ClientName.Buffer );
        free( list->tickets[i].ServerRealm.Buffer );
        free( list->tickets[i].ServerName.Buffer );
    }

    free( list->tickets );
}

static NTSTATUS query_ticket_cache( void *args )
{
    struct query_ticket_cache_params *params = args;
    struct ticket_list list = { 0 };
    NTSTATUS status;

    status = kerberos_fill_ticket_list( &list );

    if (status == STATUS_SUCCESS) status = copy_tickets_to_client( &list, params->resp, params->out_size );

    free_tickets_in_list( &list );
    return status;
}

static OM_uint32 get_context_flags( gss_ctx_id_t ctx )
{
    OM_uint32 ret, minor_status, flags;
    ret = gss_inquire_context( &minor_status, ctx, NULL, NULL, NULL, NULL, &flags, NULL, NULL );
    return ret == GSS_S_COMPLETE ? flags : 0;
}

static BOOL is_dce_style_context( gss_ctx_id_t ctx )
{
    OM_uint32 flags = get_context_flags( ctx );
    return flags & GSS_C_DCE_STYLE;
}

static NTSTATUS status_gss_to_sspi( OM_uint32 status )
{
    switch (status)
    {
    case GSS_S_COMPLETE:             return SEC_E_OK;
    case GSS_S_BAD_MECH:             return SEC_E_SECPKG_NOT_FOUND;
    case GSS_S_BAD_SIG:              return SEC_E_MESSAGE_ALTERED;
    case GSS_S_NO_CRED:              return SEC_E_NO_CREDENTIALS;
    case GSS_S_NO_CONTEXT:           return SEC_E_INVALID_HANDLE;
    case GSS_S_DEFECTIVE_TOKEN:      return SEC_E_INVALID_TOKEN;
    case GSS_S_DEFECTIVE_CREDENTIAL: return SEC_E_NO_CREDENTIALS;
    case GSS_S_CREDENTIALS_EXPIRED:  return SEC_E_CONTEXT_EXPIRED;
    case GSS_S_CONTEXT_EXPIRED:      return SEC_E_CONTEXT_EXPIRED;
    case GSS_S_BAD_QOP:              return SEC_E_QOP_NOT_SUPPORTED;
    case GSS_S_CONTINUE_NEEDED:      return SEC_I_CONTINUE_NEEDED;
    case GSS_S_DUPLICATE_TOKEN:      return SEC_E_INVALID_TOKEN;
    case GSS_S_OLD_TOKEN:            return SEC_E_INVALID_TOKEN;
    case GSS_S_UNSEQ_TOKEN:          return SEC_E_OUT_OF_SEQUENCE;
    case GSS_S_GAP_TOKEN:            return SEC_E_OUT_OF_SEQUENCE;
    case GSS_S_FAILURE:              return SEC_E_INTERNAL_ERROR;

    default:
        FIXME( "couldn't convert status %#x to NTSTATUS\n", status );
        return SEC_E_INTERNAL_ERROR;
    }
}

static void trace_gss_status_ex( OM_uint32 code, int type )
{
    OM_uint32 ret, minor_status;
    gss_buffer_desc buf;
    OM_uint32 msg_ctx = 0;

    for (;;)
    {
        ret = gss_display_status( &minor_status, code, type, GSS_C_NULL_OID, &msg_ctx, &buf );
        if (GSS_ERROR( ret ))
        {
            TRACE( "gss_display_status(%#x, %d) returned %#x minor status %#x\n", code, type, ret, minor_status );
            return;
        }
        TRACE( "GSS-API error: %#x: %s\n", code, debugstr_an(buf.value, buf.length) );
        gss_release_buffer( &minor_status, &buf );
        if (!msg_ctx) return;
    }
}

static void trace_gss_status( OM_uint32 major_status, OM_uint32 minor_status )
{
    if (TRACE_ON(kerberos))
    {
        trace_gss_status_ex( major_status, GSS_C_GSS_CODE );
        trace_gss_status_ex( minor_status, GSS_C_MECH_CODE );
    }
}

static inline gss_ctx_id_t ctxhandle_sspi_to_gss( UINT64 handle )
{
    return (gss_ctx_id_t)(ULONG_PTR)handle;
}

static inline gss_cred_id_t credhandle_sspi_to_gss( UINT64 handle )
{
    return (gss_cred_id_t)(ULONG_PTR)handle;
}

static inline void ctxhandle_gss_to_sspi( gss_ctx_id_t handle, UINT64 *ctx )
{
    *ctx = (ULONG_PTR)handle;
}

static inline void credhandle_gss_to_sspi( gss_cred_id_t handle, UINT64 *cred )
{
    *cred = (ULONG_PTR)handle;
}

static ULONG flags_gss_to_asc_ret( ULONG flags )
{
    ULONG ret = 0;
    if (flags & GSS_C_DELEG_FLAG)    ret |= ASC_RET_DELEGATE;
    if (flags & GSS_C_MUTUAL_FLAG)   ret |= ASC_RET_MUTUAL_AUTH;
    if (flags & GSS_C_REPLAY_FLAG)   ret |= ASC_RET_REPLAY_DETECT;
    if (flags & GSS_C_SEQUENCE_FLAG) ret |= ASC_RET_SEQUENCE_DETECT;
    if (flags & GSS_C_CONF_FLAG)     ret |= ASC_RET_CONFIDENTIALITY;
    if (flags & GSS_C_INTEG_FLAG)    ret |= ASC_RET_INTEGRITY;
    if (flags & GSS_C_ANON_FLAG)     ret |= ASC_RET_NULL_SESSION;
    if (flags & GSS_C_DCE_STYLE)     ret |= ASC_RET_USED_DCE_STYLE;
    if (flags & GSS_C_IDENTIFY_FLAG) ret |= ASC_RET_IDENTIFY;
    if (flags & GSS_C_EXTENDED_ERROR_FLAG) ret |= ASC_RET_EXTENDED_ERROR;
    return ret;
}

static NTSTATUS accept_context( void *args )
{
    struct accept_context_params *params = args;
    OM_uint32 ret, minor_status, ret_flags = 0, expiry_time;
    gss_cred_id_t cred_handle = credhandle_sspi_to_gss( params->credential );
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( params->context );
    gss_buffer_desc input_token, output_token;

    input_token.length  = params->input_token_length;
    input_token.value   = params->input_token;
    output_token.length = 0;
    output_token.value  = NULL;

    ret = gss_accept_sec_context( &minor_status, &ctx_handle, cred_handle, &input_token, GSS_C_NO_CHANNEL_BINDINGS,
                                   NULL, NULL, &output_token, &ret_flags, &expiry_time, NULL );
    TRACE( "gss_accept_sec_context returned %#x minor status %#x ret_flags %#x\n", ret, minor_status, ret_flags );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE || ret == GSS_S_CONTINUE_NEEDED)
    {
        if (output_token.length > *params->output_token_length) /* FIXME: check if larger buffer exists */
        {
            TRACE( "buffer too small %lu > %u\n",
                   (SIZE_T)output_token.length, *params->output_token_length );
            gss_release_buffer( &minor_status, &output_token );
            gss_delete_sec_context( &minor_status, &ctx_handle, GSS_C_NO_BUFFER );
            return SEC_E_BUFFER_TOO_SMALL;
        }
        *params->output_token_length = output_token.length;
        memcpy( params->output_token, output_token.value, output_token.length );
        gss_release_buffer( &minor_status, &output_token );

        ctxhandle_gss_to_sspi( ctx_handle, params->new_context );
        if (params->context_attr) *params->context_attr = flags_gss_to_asc_ret( ret_flags );
        *params->expiry = expiry_time;
    }

    return status_gss_to_sspi( ret );
}

/* ReactOS: get a TGT with the password. It goes into the logon session's
 * cache (the default one) when that holds no other client, otherwise into a
 * cache of its own; *ccname receives the cache to build the credential on. */
static NTSTATUS init_creds( const char *user_at_domain, const char *password, char **ccname )
{
    krb5_context ctx;
    krb5_principal principal = NULL, cache_princ = NULL;
    krb5_get_init_creds_opt *options = NULL;
    krb5_ccache cache = NULL;
    krb5_creds creds;
    krb5_error_code err;
    char *name;

    *ccname = NULL;
    if (!user_at_domain) return STATUS_SUCCESS;
    if ((err = krb5_init_context( &ctx ))) return krb5_error_to_status( err );
    if ((err = krb5_parse_name_flags( ctx, user_at_domain, 0, &principal ))) goto done;
    if ((err = krb5_cc_default( ctx, &cache ))) goto done;
    if (!krb5_cc_get_principal( ctx, cache, &cache_princ ))
    {
        if (!krb5_principal_compare( ctx, cache_princ, principal ))
        {
            krb5_cc_close( ctx, cache );
            cache = NULL;
            if ((err = krb5_cc_new_unique( ctx, "MEMORY", NULL, &cache ))) goto done;
        }
        krb5_free_principal( ctx, cache_princ );
    }
    if ((err = krb5_get_init_creds_opt_alloc( ctx, &options ))) goto done;
    if ((err = krb5_get_init_creds_password( ctx, &creds, principal, password, 0, NULL, 0, NULL, options ))) goto done;
    if (!(err = krb5_cc_initialize( ctx, cache, principal )))
        err = krb5_cc_store_cred( ctx, cache, &creds );
    krb5_free_cred_contents( ctx, &creds );
    if (err) goto done;

    if (!(err = krb5_cc_get_full_name( ctx, cache, &name )))
    {
        *ccname = strdup( name );
        krb5_free_string( ctx, name );
        if (!*ccname) err = ENOMEM;
    }
    TRACE( "TGT for %s in %s\n", debugstr_a(user_at_domain), debugstr_a(*ccname) );

done:
    if (cache) krb5_cc_close( ctx, cache );
    if (principal) krb5_free_principal( ctx, principal );
    if (options) krb5_get_init_creds_opt_free( ctx, options );
    krb5_free_context( ctx );
    return krb5_error_to_status( err );
}

/* ReactOS: an acceptor has no keytab, only its account's password. Put the
 * keys of its usual enctypes, salted the default way, in a MEMORY keytab:
 * with no acceptor name krb5_rd_req tries every key in it. A MEMORY keytab
 * goes away with its last handle, so the caller closes *ret_keytab once the
 * acceptor credential holds its own; it then lives as long as that. */
static NTSTATUS init_keytab( const char *user_at_domain, const char *password, char **ktname,
                             krb5_context *ret_ctx, krb5_keytab *ret_keytab )
{
    static const krb5_enctype enctypes[] =
    {
        ENCTYPE_AES256_CTS_HMAC_SHA1_96,
        ENCTYPE_AES128_CTS_HMAC_SHA1_96,
        ENCTYPE_ARCFOUR_HMAC,
    };
    static LONG keytab_id;
    krb5_context ctx;
    krb5_principal principal = NULL;
    krb5_keytab keytab = NULL;
    krb5_keytab_entry entry;
    krb5_data salt = { 0 }, pwd;
    krb5_error_code err;
    char name[64];
    unsigned int i;

    *ktname = NULL;
    *ret_ctx = NULL;
    *ret_keytab = NULL;
    if ((err = krb5_init_context( &ctx ))) return krb5_error_to_status( err );
    if ((err = krb5_parse_name_flags( ctx, user_at_domain, 0, &principal ))) goto done;
    if ((err = krb5_principal2salt( ctx, principal, &salt ))) goto done;
    sprintf( name, "MEMORY:kerberos_acceptor_%ld", InterlockedIncrement( &keytab_id ) );
    if ((err = krb5_kt_resolve( ctx, name, &keytab ))) goto done;

    pwd.data = (char *)password;
    pwd.length = strlen( password );
    for (i = 0; i < ARRAYSIZE(enctypes); i++)
    {
        memset( &entry, 0, sizeof(entry) );
        entry.principal = principal;
        entry.vno = 0;
        if (krb5_c_string_to_key( ctx, enctypes[i], &pwd, &salt, &entry.key )) continue;
        err = krb5_kt_add_entry( ctx, keytab, &entry );
        krb5_free_keyblock_contents( ctx, &entry.key );
        if (err) goto done;
    }
    if (!(*ktname = strdup( name ))) err = ENOMEM;

done:
    krb5_free_data_contents( ctx, &salt );
    if (principal) krb5_free_principal( ctx, principal );
    if (!err)
    {
        *ret_ctx = ctx;
        *ret_keytab = keytab;
        return STATUS_SUCCESS;
    }
    if (keytab) krb5_kt_close( ctx, keytab );
    krb5_free_context( ctx );
    return krb5_error_to_status( err );
}

static NTSTATUS import_name( const char *src, gss_name_t *dst )
{
    OM_uint32 ret, minor_status;
    gss_buffer_desc buf;

    gss_OID type = GSS_C_NO_OID;
    char *hostbased = NULL, *slash;

    /* ReactOS: an SPN without a realm ("HTTP/web.example.com") names a
     * host-based service: let krb5 find the host's realm or use referrals,
     * as Windows does, instead of assuming the default realm */
    if (!strchr( src, '@' ) && (slash = strchr( src, '/' )) && !strchr( slash + 1, '/' ) &&
        (hostbased = strdup( src )))
    {
        hostbased[slash - src] = '@';
        type = GSS_C_NT_HOSTBASED_SERVICE;
        src = hostbased;
    }

    buf.length = strlen( src );
    buf.value  = (void *)src;
    ret = gss_import_name( &minor_status, &buf, type, dst );
    free( hostbased );
    TRACE( "gss_import_name returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    return status_gss_to_sspi( ret );
}

static NTSTATUS acquire_credentials_handle( void *args )
{
    struct acquire_credentials_handle_params *params = args;
    OM_uint32 ret, minor_status, expiry_time;
    gss_name_t name = GSS_C_NO_NAME;
    gss_cred_usage_t cred_usage;
    gss_cred_id_t cred_handle;
    gss_key_value_element_desc store_elements[2];
    gss_key_value_set_desc store = { 0, store_elements };
    char *ccname = NULL, *ktname = NULL;
    krb5_context kt_ctx = NULL;
    krb5_keytab keytab = NULL;
    NTSTATUS status;

    switch (params->credential_use)
    {
    case SECPKG_CRED_INBOUND:
        cred_usage = GSS_C_ACCEPT;
        break;

    case SECPKG_CRED_BOTH:
    case SECPKG_CRED_OUTBOUND:
        cred_usage = params->credential_use == SECPKG_CRED_OUTBOUND ? GSS_C_INITIATE : GSS_C_BOTH;
        break;

    default:
        return SEC_E_UNKNOWN_CREDENTIALS;
    }

    /* ReactOS: explicit credentials give a TGT for initiating and the
     * password-derived keys for accepting */
    if (params->username && params->password)
    {
        if (cred_usage != GSS_C_ACCEPT)
        {
            if ((status = init_creds( params->username, params->password, &ccname ))) return status;
            store_elements[store.count].key = "ccache";
            store_elements[store.count++].value = ccname;
        }
        if (cred_usage != GSS_C_INITIATE)
        {
            if ((status = init_keytab( params->username, params->password, &ktname, &kt_ctx, &keytab ))) goto done;
            store_elements[store.count].key = "keytab";
            store_elements[store.count++].value = ktname;
        }
    }

    if (params->principal && (status = import_name( params->principal, &name ))) goto done;

    if (store.count)
        ret = gss_acquire_cred_from( &minor_status, name, GSS_C_INDEFINITE, GSS_C_NULL_OID_SET, cred_usage,
                                     &store, &cred_handle, NULL, &expiry_time );
    else
        ret = gss_acquire_cred( &minor_status, name, GSS_C_INDEFINITE, GSS_C_NULL_OID_SET, cred_usage,
                                &cred_handle, NULL, &expiry_time );
    TRACE( "gss_acquire_cred returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE)
    {
        credhandle_gss_to_sspi( cred_handle, params->credential );
        *params->expiry = expiry_time;
    }

    if (name != GSS_C_NO_NAME) gss_release_name( &minor_status, &name );
    status = status_gss_to_sspi( ret );
done:
    if (keytab) krb5_kt_close( kt_ctx, keytab );
    if (kt_ctx) krb5_free_context( kt_ctx );
    free( ccname );
    free( ktname );
    return status;
}

static NTSTATUS delete_context( void *args )
{
    const struct delete_context_params *params = args;
    OM_uint32 ret, minor_status;
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( params->context );

    ret = gss_delete_sec_context( &minor_status, &ctx_handle, GSS_C_NO_BUFFER );
    TRACE( "gss_delete_sec_context returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    return status_gss_to_sspi( ret );
}

static NTSTATUS export_context( void *args )
{
    struct export_context_params *params = args;
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( *params->context );
    gss_buffer_desc data = GSS_C_EMPTY_BUFFER;
    OM_uint32 ret, minor_status;
    NTSTATUS status = STATUS_SUCCESS;

    ret = gss_export_sec_context( &minor_status, &ctx_handle, &data );
    TRACE( "gss_export_sec_context returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret ))
    {
        trace_gss_status( ret, minor_status );
        return status_gss_to_sspi( ret );
    }

    /* FIXME: don't re-import the context on Lsa side */
    ret = gss_import_sec_context( &minor_status, &data, &ctx_handle );
    TRACE( "gss_import_sec_context returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret ))
    {
        gss_release_buffer(&minor_status, &data);
        *params->context = 0;
        trace_gss_status( ret, minor_status );
        return status_gss_to_sspi( ret );
    }

    TRACE( "exported context size: %d\n", (int)data.length );
    if (*params->size < data.length)
        status = STATUS_BUFFER_TOO_SMALL;
    else
        memcpy( params->buf, data.value, data.length );
    ctxhandle_gss_to_sspi( ctx_handle, params->context );
    *params->size = data.length;
    gss_release_buffer(&minor_status, &data);
    return status;
}

static NTSTATUS free_credentials_handle( void *args )
{
    const struct free_credentials_handle_params *params = args;
    OM_uint32 ret, minor_status;
    gss_cred_id_t cred = credhandle_sspi_to_gss( params->credential );

    ret = gss_release_cred( &minor_status, &cred );
    TRACE( "gss_release_cred returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    return status_gss_to_sspi( ret );
}

static NTSTATUS import_context( void *args )
{
    struct import_context_params *params = args;
    gss_ctx_id_t ctx_handle = GSS_C_NO_CONTEXT;
    OM_uint32 ret, minor_status;
    gss_buffer_desc data;

    data.length = params->size;
    data.value = params->buf;
    ret = gss_import_sec_context( &minor_status, &data, &ctx_handle );
    TRACE( "gss_import_sec_context returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );

    ctxhandle_gss_to_sspi( ctx_handle, params->context );
    return status_gss_to_sspi( ret );
}

static ULONG flags_isc_req_to_gss( ULONG flags )
{
    ULONG ret = 0;
    if (flags & ISC_REQ_DELEGATE)        ret |= GSS_C_DELEG_FLAG;
    if (flags & ISC_REQ_MUTUAL_AUTH)     ret |= GSS_C_MUTUAL_FLAG;
    if (flags & ISC_REQ_REPLAY_DETECT)   ret |= GSS_C_REPLAY_FLAG;
    if (flags & ISC_REQ_SEQUENCE_DETECT) ret |= GSS_C_SEQUENCE_FLAG;
    if (flags & ISC_REQ_CONFIDENTIALITY) ret |= GSS_C_CONF_FLAG;
    if (flags & ISC_REQ_INTEGRITY)       ret |= GSS_C_INTEG_FLAG;
    if (flags & ISC_REQ_NULL_SESSION)    ret |= GSS_C_ANON_FLAG;
    if (flags & ISC_REQ_USE_DCE_STYLE)   ret |= GSS_C_DCE_STYLE;
    if (flags & ISC_REQ_IDENTIFY)        ret |= GSS_C_IDENTIFY_FLAG;
    if (flags & ISC_REQ_EXTENDED_ERROR)  ret |= GSS_C_EXTENDED_ERROR_FLAG;
    return ret;
}

static ULONG flags_gss_to_isc_ret( ULONG flags )
{
    ULONG ret = 0;
    if (flags & GSS_C_DELEG_FLAG)    ret |= ISC_RET_DELEGATE;
    if (flags & GSS_C_MUTUAL_FLAG)   ret |= ISC_RET_MUTUAL_AUTH;
    if (flags & GSS_C_REPLAY_FLAG)   ret |= ISC_RET_REPLAY_DETECT;
    if (flags & GSS_C_SEQUENCE_FLAG) ret |= ISC_RET_SEQUENCE_DETECT;
    if (flags & GSS_C_CONF_FLAG)     ret |= ISC_RET_CONFIDENTIALITY;
    if (flags & GSS_C_INTEG_FLAG)    ret |= ISC_RET_INTEGRITY;
    if (flags & GSS_C_ANON_FLAG)     ret |= ISC_RET_NULL_SESSION;
    if (flags & GSS_C_DCE_STYLE)     ret |= ISC_RET_USED_DCE_STYLE;
    if (flags & GSS_C_IDENTIFY_FLAG) ret |= ISC_RET_IDENTIFY;
    if (flags & GSS_C_EXTENDED_ERROR_FLAG) ret |= ISC_RET_EXTENDED_ERROR;
    return ret;
}

static NTSTATUS initialize_context( void *args )
{
    struct initialize_context_params *params = args;
    OM_uint32 ret, minor_status, ret_flags = 0, expiry_time, req_flags = flags_isc_req_to_gss( params->context_req );
    gss_cred_id_t cred_handle = credhandle_sspi_to_gss( params->credential );
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( params->context );
    gss_buffer_desc input_token, output_token;
    gss_name_t target = GSS_C_NO_NAME;
    NTSTATUS status;

    input_token.length = params->input_token_length;
    input_token.value  = params->input_token;
    output_token.length = 0;
    output_token.value  = NULL;

    if (params->target_name && (status = import_name( params->target_name, &target ))) return status;

    if (req_flags & GSS_C_CONF_FLAG) req_flags |= GSS_C_INTEG_FLAG;

    ret = gss_init_sec_context( &minor_status, cred_handle, &ctx_handle, target, GSS_C_NO_OID, req_flags, 0,
                                 GSS_C_NO_CHANNEL_BINDINGS, &input_token, NULL, &output_token, &ret_flags,
                                 &expiry_time );
    TRACE( "gss_init_sec_context returned %#x minor status %#x ret_flags %#x\n", ret, minor_status, ret_flags );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    /* ReactOS: Negotiate falls back to NTLM on these, so report them */
    if (GSS_ERROR( ret ) && minor_status && krb5_error_to_status( minor_status ) != SEC_E_INTERNAL_ERROR)
    {
        if (target != GSS_C_NO_NAME) gss_release_name( &minor_status, &target );
        return krb5_error_to_status( minor_status );
    }
    if (ret == GSS_S_COMPLETE || ret == GSS_S_CONTINUE_NEEDED)
    {
        if (output_token.length > *params->output_token_length) /* FIXME: check if larger buffer exists */
        {
            TRACE( "buffer too small %lu > %u\n", (SIZE_T)output_token.length, *params->output_token_length);
            gss_release_buffer( &minor_status, &output_token );
            gss_delete_sec_context( &minor_status, &ctx_handle, GSS_C_NO_BUFFER );
            if (target != GSS_C_NO_NAME) gss_release_name( &minor_status, &target );
            return SEC_E_INCOMPLETE_MESSAGE;
        }
        *params->output_token_length = output_token.length;
        memcpy( params->output_token, output_token.value, output_token.length );
        gss_release_buffer( &minor_status, &output_token );

        ctxhandle_gss_to_sspi( ctx_handle, params->new_context );
        if (params->context_attr) *params->context_attr = flags_gss_to_isc_ret( ret_flags );
        *params->expiry = expiry_time;
    }

    if (target != GSS_C_NO_NAME) gss_release_name( &minor_status, &target );
    return status_gss_to_sspi( ret );
}

static NTSTATUS make_signature( void *args )
{
    struct make_signature_params *params = args;
    OM_uint32 ret, minor_status;
    gss_buffer_desc data_buffer, token_buffer;
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( params->context );

    data_buffer.length  = params->data_length;
    data_buffer.value   = params->data;
    token_buffer.length = 0;
    token_buffer.value  = NULL;

    ret = gss_get_mic( &minor_status, ctx_handle, GSS_C_QOP_DEFAULT, &data_buffer, &token_buffer );
    TRACE( "gss_get_mic returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE)
    {
        memcpy( params->token, token_buffer.value, token_buffer.length );
        *params->token_length = token_buffer.length;
        gss_release_buffer( &minor_status, &token_buffer );
    }

    return status_gss_to_sspi( ret );
}

#define KERBEROS_MAX_SIGNATURE        64
#define KERBEROS_SECURITY_TRAILER     64
#define KERBEROS_MAX_SIGNATURE_DCE    28
#define KERBEROS_SECURITY_TRAILER_DCE 76

static NTSTATUS get_session_key( gss_ctx_id_t ctx, SecPkgContext_SessionKey *key )
{
    gss_OID_desc GSS_C_INQ_SSPI_SESSION_KEY =
        { 11, (void *)"\x2a\x86\x48\x86\xf7\x12\x01\x02\x02\x05\x05" }; /* 1.2.840.113554.1.2.2.5.5 */
    OM_uint32 ret, minor_status;
    gss_buffer_set_t buffer_set = GSS_C_NO_BUFFER_SET;

    ret = gss_inquire_sec_context_by_oid( &minor_status, ctx, &GSS_C_INQ_SSPI_SESSION_KEY, &buffer_set );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret != GSS_S_COMPLETE) return STATUS_INTERNAL_ERROR;

    if (buffer_set == GSS_C_NO_BUFFER_SET || buffer_set->count != 2)
    {
        gss_release_buffer_set( &minor_status, &buffer_set );
        return STATUS_INTERNAL_ERROR;
    }

    if (key->SessionKeyLength < buffer_set->elements[0].length )
    {
        key->SessionKeyLength = buffer_set->elements[0].length;
        gss_release_buffer_set( &minor_status, &buffer_set );
        return STATUS_BUFFER_TOO_SMALL;
    }

    memcpy( key->SessionKey, buffer_set->elements[0].value, buffer_set->elements[0].length );
    key->SessionKeyLength = buffer_set->elements[0].length;

    gss_release_buffer_set( &minor_status, &buffer_set );
    return STATUS_SUCCESS;
}

static NTSTATUS query_context_attributes( void *args )
{
    struct query_context_attributes_params *params = args;
    switch (params->attr)
    {
    case SECPKG_ATTR_SESSION_KEY:
    {
        SecPkgContext_SessionKey *key = (SecPkgContext_SessionKey *)params->buf;
        gss_ctx_id_t ctx  = ctxhandle_sspi_to_gss( params->context );

        return get_session_key( ctx, key );
    }
    case SECPKG_ATTR_NAMES:
    {
        /* ReactOS: the client principal, on both sides of the context */
        SecPkgContext_NamesW *names = (SecPkgContext_NamesW *)params->buf;
        gss_ctx_id_t ctx = ctxhandle_sspi_to_gss( params->context );
        gss_name_t src = GSS_C_NO_NAME;
        gss_buffer_desc buf;
        OM_uint32 ret, minor_status;
        int len;

        ret = gss_inquire_context( &minor_status, ctx, &src, NULL, NULL, NULL, NULL, NULL, NULL );
        if (ret != GSS_S_COMPLETE) return status_gss_to_sspi( ret );
        ret = gss_display_name( &minor_status, src, &buf, NULL );
        gss_release_name( &minor_status, &src );
        if (ret != GSS_S_COMPLETE) return status_gss_to_sspi( ret );

        len = MultiByteToWideChar( CP_UTF8, 0, buf.value, buf.length, NULL, 0 );
        if (!(names->sUserName = malloc( (len + 1) * sizeof(WCHAR) )))
        {
            gss_release_buffer( &minor_status, &buf );
            return SEC_E_INSUFFICIENT_MEMORY;
        }
        MultiByteToWideChar( CP_UTF8, 0, buf.value, buf.length, names->sUserName, len );
        names->sUserName[len] = 0;
        gss_release_buffer( &minor_status, &buf );
        return SEC_E_OK;
    }
    case SECPKG_ATTR_SIZES:
    {
        SecPkgContext_Sizes *sizes = (SecPkgContext_Sizes *)params->buf;
        ULONG size_max_signature, size_security_trailer;
        gss_ctx_id_t ctx  = ctxhandle_sspi_to_gss( params->context );

        if (is_dce_style_context( ctx ))
        {
            size_max_signature = KERBEROS_MAX_SIGNATURE_DCE;
            size_security_trailer = KERBEROS_SECURITY_TRAILER_DCE;
        }
        else
        {
            size_max_signature = KERBEROS_MAX_SIGNATURE;
            size_security_trailer = KERBEROS_SECURITY_TRAILER;
        }
        sizes->cbMaxToken        = KERBEROS_MAX_BUF;
        sizes->cbMaxSignature    = size_max_signature;
        sizes->cbBlockSize       = 8;
        sizes->cbSecurityTrailer = size_security_trailer;
        return SEC_E_OK;
    }
    default:
        FIXME( "unhandled attribute %u\n", params->attr );
        break;
    }

    return SEC_E_UNSUPPORTED_FUNCTION;
}

static NTSTATUS seal_message_vector( gss_ctx_id_t ctx, const struct seal_message_params *params )
{
    gss_iov_buffer_desc iov[4];
    OM_uint32 ret, minor_status;
    int conf_flag, conf_state;

    if (!params->qop)
        conf_flag = 1; /* confidentiality + integrity */
    else if (params->qop == SECQOP_WRAP_NO_ENCRYPT)
        conf_flag = 0; /* only integrity */
    else
    {
        FIXME( "QOP %#x not supported\n", params->qop );
        return SEC_E_UNSUPPORTED_FUNCTION;
    }

    iov[0].type          = GSS_IOV_BUFFER_TYPE_SIGN_ONLY | GSS_IOV_BUFFER_FLAG_ALLOCATE;
    iov[0].buffer.length = 0;
    iov[0].buffer.value  = NULL;

    iov[1].type          = GSS_IOV_BUFFER_TYPE_DATA;
    iov[1].buffer.length = params->data_length;
    iov[1].buffer.value  = params->data;

    iov[2].type          = GSS_IOV_BUFFER_TYPE_SIGN_ONLY | GSS_IOV_BUFFER_FLAG_ALLOCATE;
    iov[2].buffer.length = 0;
    iov[2].buffer.value  = NULL;

    iov[3].type          = GSS_IOV_BUFFER_TYPE_HEADER | GSS_IOV_BUFFER_FLAG_ALLOCATE;
    iov[3].buffer.length = 0;
    iov[3].buffer.value  = NULL;

    ret = gss_wrap_iov( &minor_status, ctx, conf_flag, GSS_C_QOP_DEFAULT, &conf_state, iov, 4 );
    TRACE( "gss_wrap_iov returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE)
    {
        /* ReactOS: the caller sized the token buffer from cbSecurityTrailer */
        if (iov[3].buffer.length > *params->token_length)
        {
            gss_release_iov_buffer( &minor_status, iov, 4 );
            return SEC_E_BUFFER_TOO_SMALL;
        }
        memcpy( params->token, iov[3].buffer.value, iov[3].buffer.length );
        *params->token_length = iov[3].buffer.length;
        gss_release_iov_buffer( &minor_status, iov, 4 );
    }

    return status_gss_to_sspi( ret );
}


static NTSTATUS seal_message( void *args )
{
    struct seal_message_params *params = args;
    gss_ctx_id_t ctx = ctxhandle_sspi_to_gss( params->context );
    OM_uint32 flags = get_context_flags( ctx );

    if (params->qop != SECQOP_WRAP_NO_ENCRYPT && !(flags & GSS_C_CONF_FLAG))
        return SEC_E_UNSUPPORTED_FUNCTION;

    /* ReactOS: like Windows, the token buffer holds the token header (the
     * rotated trailer included) and the data is sealed in place, whatever
     * the style; joined they are a plain RFC 4121/1964 wrap token */
    return seal_message_vector( ctx, params );
}

static NTSTATUS unseal_message_vector( gss_ctx_id_t ctx, struct unseal_message_params *params )
{
    gss_iov_buffer_desc iov[4];
    OM_uint32 ret, minor_status;
    int conf_state;

    if (params->stream_length)
    {
        iov[0].type          = GSS_IOV_BUFFER_TYPE_STREAM;
        iov[0].buffer.length = params->stream_length;
        iov[0].buffer.value  = params->stream;

        iov[1].type          = GSS_IOV_BUFFER_TYPE_DATA;
        iov[1].buffer.length = 0;
        iov[1].buffer.value  = NULL;

        ret = gss_unwrap_iov( &minor_status, ctx, &conf_state, NULL, iov, 2 );
        TRACE( "gss_unwrap_iov returned %#x minor status %#x\n", ret, minor_status );
        if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
        if (ret == GSS_S_COMPLETE)
        {
            *params->data = iov[1].buffer.value;
            *params->data_length = iov[1].buffer.length;

            if (params->qop)
                *params->qop = conf_state ? 0 : SECQOP_WRAP_NO_ENCRYPT;
        }
        return status_gss_to_sspi( ret );
    }

    iov[0].type          = GSS_IOV_BUFFER_TYPE_SIGN_ONLY;
    iov[0].buffer.length = 0;
    iov[0].buffer.value  = NULL;

    iov[1].type          = GSS_IOV_BUFFER_TYPE_DATA;
    iov[1].buffer.length = *params->data_length;
    iov[1].buffer.value  = *params->data;

    iov[2].type          = GSS_IOV_BUFFER_TYPE_SIGN_ONLY;
    iov[2].buffer.length = 0;
    iov[2].buffer.value  = NULL;

    iov[3].type          = GSS_IOV_BUFFER_TYPE_HEADER;
    iov[3].buffer.length = params->token_length;
    iov[3].buffer.value  = params->token;

    ret = gss_unwrap_iov( &minor_status, ctx, &conf_state, NULL, iov, 4 );
    TRACE( "gss_unwrap_iov returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE && params->qop)
    {
        *params->qop = (conf_state ? 0 : SECQOP_WRAP_NO_ENCRYPT);
    }
    return status_gss_to_sspi( ret );
}


static NTSTATUS unseal_message( void *args )
{
    struct unseal_message_params *params = args;
    gss_ctx_id_t ctx = ctxhandle_sspi_to_gss( params->context );

    return unseal_message_vector( ctx, params );
}

static NTSTATUS verify_signature( void *args )
{
    struct verify_signature_params *params = args;
    OM_uint32 ret, minor_status;
    gss_buffer_desc data_buffer, token_buffer;
    gss_ctx_id_t ctx_handle = ctxhandle_sspi_to_gss( params->context );

    data_buffer.length  = params->data_length;
    data_buffer.value   = params->data;
    token_buffer.length = params->token_length;
    token_buffer.value  = params->token;

    ret = gss_verify_mic( &minor_status, ctx_handle, &data_buffer, &token_buffer, NULL );
    TRACE( "gss_verify_mic returned %#x minor status %#x\n", ret, minor_status );
    if (GSS_ERROR( ret )) trace_gss_status( ret, minor_status );
    if (ret == GSS_S_COMPLETE && params->qop) *params->qop = 0;

    return status_gss_to_sspi( ret );
}

static NTSTATUS (*const krb5_funcs[])( void * ) =
{
    accept_context,
    acquire_credentials_handle,
    delete_context,
    export_context,
    free_credentials_handle,
    import_context,
    initialize_context,
    make_signature,
    query_context_attributes,
    query_ticket_cache,
    seal_message,
    unseal_message,
    verify_signature,
};

C_ASSERT( sizeof(krb5_funcs) / sizeof(krb5_funcs[0]) == unix_funcs_count );

NTSTATUS krb5_unix_call( enum unix_funcs code, void *params )
{
    return krb5_funcs[code]( params );
}
