/*
 * PROJECT:     ReactOS Kerberos 5 library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     A replay cache kept in memory, shared by the whole process
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

/*
 * Windows keeps the Kerberos replay cache in lsass' memory. The default MIT
 * one is a file under the local application data folder, which LocalSystem
 * may not be able to create; this "memory" type keeps the authenticators of
 * all the acceptors of the process in one k5_memrcache instead, for as long
 * as their clock skew lasts.
 */

#include "k5-int.h"
#include "k5-thread.h"
#include "../lib/krb5/rcache/rc-int.h"
#include "../lib/krb5/rcache/memrcache.h"

static k5_mutex_t memory_lock = K5_MUTEX_PARTIAL_INITIALIZER;
static k5_memrcache memory_rcache;

int
krb5int_rc_memory_initialize(void)
{
    return k5_mutex_finish_init(&memory_lock);
}

void
krb5int_rc_memory_finalize(void)
{
    k5_mutex_destroy(&memory_lock);
}

static krb5_error_code
memory_resolve(krb5_context context, const char *residual, void **rcdata_out)
{
    *rcdata_out = NULL;
    return 0;
}

static void
memory_close(krb5_context context, void *rcdata)
{
}

static krb5_error_code
memory_store(krb5_context context, void *rcdata, const krb5_data *tag)
{
    krb5_error_code ret = 0;

    k5_mutex_lock(&memory_lock);
    if (memory_rcache == NULL)
        ret = k5_memrcache_create(context, &memory_rcache);
    if (ret == 0)
        ret = k5_memrcache_store(context, memory_rcache, tag);
    k5_mutex_unlock(&memory_lock);
    return ret;
}

const krb5_rc_ops k5_rc_memory_ops = {
    "memory",
    memory_resolve,
    memory_close,
    memory_store
};
