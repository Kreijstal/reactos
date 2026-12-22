/*
 * PROJECT:     ReactOS MIT krb5 port
 * LICENSE:     MIT (https://spdx.org/licenses/MIT.html)
 * PURPOSE:     What lib/win_glue.c provides to the MIT Windows DLLs, for a
 *              static library linked into kerberos.dll (whose DllMain runs
 *              the library initializers)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "k5-int.h"

/* No version server, no CCAPI DLL */
krb5_error_code krb5_vercheck(void)
{
    return 0;
}

void krb5_win_ccdll_load(krb5_context context)
{
}

/* strtok_r, as msvcrt has strtok_s only from NT 6.0 on */
char *krb5int_strtok_r(char *str, const char *delim, char **context)
{
    char *end;

    if (!str)
        str = *context;
    str += strspn(str, delim);
    if (!*str)
    {
        *context = str;
        return NULL;
    }
    end = str + strcspn(str, delim);
    if (*end)
        *end++ = 0;
    *context = end;
    return str;
}

/* The module the library is linked into */
HINSTANCE get_lib_instance(void)
{
    MEMORY_BASIC_INFORMATION Info;

    if (!VirtualQuery((LPCVOID)get_lib_instance, &Info, sizeof(Info)))
        return NULL;
    return (HINSTANCE)Info.AllocationBase;
}
