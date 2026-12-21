/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */
#pragma once

static inline BOOL gatt_ioctl( HANDLE device, DWORD code, void *in, DWORD in_size, void *out, DWORD out_size, DWORD *bytes )
{
    OVERLAPPED ovl = {0};
    BOOL ret;
    DWORD error;

    ovl.hEvent = CreateEventW( NULL, TRUE, FALSE, NULL );
    if (!ovl.hEvent)
        return FALSE;
    ret = DeviceIoControl( device, code, in, in_size, out, out_size, bytes, &ovl );
    if (!ret && GetLastError() == ERROR_IO_PENDING)
        ret = GetOverlappedResult( device, &ovl, bytes, TRUE );
    error = GetLastError();
    CloseHandle( ovl.hEvent );
    if (!ret) SetLastError( error );
    return ret;
}

/* The radio reports the total count, including entries that did not fit.
 * Only the prefix present in the returned byte count is safe to copy. */
static inline HRESULT gatt_list_result( void *buf, USHORT capacity, USHORT *actual,
                                        const void *entries, ULONG count, DWORD bytes,
                                        DWORD header_size, DWORD entry_size )
{
    ULONG copied = min( count, capacity );

    if (count > 0xffff || bytes < header_size || copied > (bytes - header_size) / entry_size)
        return HRESULT_FROM_WIN32( ERROR_INVALID_DATA );
    *actual = (USHORT)count;
    if (copied)
        memcpy( buf, entries, copied * entry_size );
    if (capacity < count)
        return HRESULT_FROM_WIN32( capacity ? ERROR_INVALID_USER_BUFFER : ERROR_MORE_DATA );
    return S_OK;
}
