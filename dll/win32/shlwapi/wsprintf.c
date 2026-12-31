/*
 * wsprintf functions
 *
 * Copyright 1996 Alexandre Julliard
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

#include <stdarg.h>
#include <string.h>
#include <stdio.h>

#include "windef.h"
#include "winbase.h"
#define NO_SHLWAPI_REG
#include "shlwapi.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(string);

/* The formats are those of ntdll, which differ from those of msvcrt */
typedef int (__cdecl *VSNPRINTF)(char *, size_t, const char *, __ms_va_list);
typedef int (__cdecl *VSNWPRINTF)(WCHAR *, size_t, const WCHAR *, __ms_va_list);

static FARPROC GetNtdllProc( LPCSTR name )
{
    return GetProcAddress( GetModuleHandleW( L"ntdll.dll" ), name );
}


/***********************************************************************
 *           wvnsprintfA   (SHLWAPI.@)
 *
 * Print formatted output to a string, up to a maximum number of chars.
 *
 * PARAMS
 * buffer [O] Destination for output string
 * maxlen [I] Maximum number of characters to write
 * spec   [I] Format string
 *
 * RETURNS
 *  Success: The number of characters written.
 *  Failure: -1.
 */
INT WINAPI wvnsprintfA( LPSTR buffer, INT maxlen, LPCSTR spec, __ms_va_list args )
{
    static VSNPRINTF ntdll_vsnprintf;
    INT ret;

    TRACE("%p %d %s\n", buffer, maxlen, debugstr_a(spec));

    if (!maxlen) return -1;
    if (maxlen < 0)
    {
        buffer[0] = 0;
        return -1;
    }

    if (!ntdll_vsnprintf) ntdll_vsnprintf = (VSNPRINTF)GetNtdllProc( "_vsnprintf" );

    /* There is no terminator if the output fills the buffer */
    ret = ntdll_vsnprintf( buffer, maxlen, spec, args );
    if (ret < 0 || ret >= maxlen)
    {
        buffer[maxlen - 1] = 0;
        return -1;
    }
    return ret;
}


/***********************************************************************
 *           wvnsprintfW   (SHLWAPI.@)
 *
 * See wvnsprintfA.
 */
INT WINAPI wvnsprintfW( LPWSTR buffer, INT maxlen, LPCWSTR spec, __ms_va_list args )
{
    static VSNWPRINTF ntdll_vsnwprintf;
    INT ret;

    TRACE("%p %d %s\n", buffer, maxlen, debugstr_w(spec));

    if (!maxlen) return -1;
    if (maxlen < 0)
    {
        buffer[0] = 0;
        return -1;
    }

    if (!ntdll_vsnwprintf) ntdll_vsnwprintf = (VSNWPRINTF)GetNtdllProc( "_vsnwprintf" );

    ret = ntdll_vsnwprintf( buffer, maxlen, spec, args );
    if (ret < 0 || ret >= maxlen)
    {
        buffer[maxlen - 1] = 0;
        return -1;
    }
    return ret;
}


/*************************************************************************
 *           wnsprintfA   (SHLWAPI.@)
 *
 * Print formatted output to a string, up to a maximum number of chars.
 *
 * PARAMS
 * lpOut      [O] Destination for output string
 * cchLimitIn [I] Maximum number of characters to write
 * lpFmt      [I] Format string
 *
 * RETURNS
 *  Success: The number of characters written.
 *  Failure: -1.
 */
int WINAPIV wnsprintfA(LPSTR lpOut, int cchLimitIn, LPCSTR lpFmt, ...)
{
    __ms_va_list valist;
    INT res;

    __ms_va_start( valist, lpFmt );
    res = wvnsprintfA( lpOut, cchLimitIn, lpFmt, valist );
    __ms_va_end( valist );
    return res;
}


/*************************************************************************
 *           wnsprintfW   (SHLWAPI.@)
 *
 * See wnsprintfA.
 */
int WINAPIV wnsprintfW(LPWSTR lpOut, int cchLimitIn, LPCWSTR lpFmt, ...)
{
    __ms_va_list valist;
    INT res;

    __ms_va_start( valist, lpFmt );
    res = wvnsprintfW( lpOut, cchLimitIn, lpFmt, valist );
    __ms_va_end( valist );
    return res;
}
