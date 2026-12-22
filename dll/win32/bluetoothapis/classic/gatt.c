/*
 * BLE Generic Attribute Profile (GATT) APIs
 *
 * Copyright 2025-2026 Vibhav Pant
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
#include <stdint.h>
#include <stdlib.h>

#include <windef.h>
#include <winbase.h>

#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <bthdef.h>
#include <winioctl.h>

#include <bthledef.h>
#include <bluetoothleapis.h>

#include <wine/winebth.h>
#include "wine/debug.h"
#include "gattpriv.h"

WINE_DEFAULT_DEBUG_CHANNEL( bluetoothapis );

static const char *debugstr_BTH_LE_UUID( const BTH_LE_UUID *uuid )
{
    if (uuid->IsShortUuid)
        return wine_dbg_sprintf("{ IsShortUuid=1 {%#x} }", uuid->Value.ShortUuid );
    return wine_dbg_sprintf( "{ IsShortUuid=0 %s }", debugstr_guid( &uuid->Value.LongUuid ) );
}

static const char *debugstr_BTH_LE_GATT_SERVICE( const BTH_LE_GATT_SERVICE *svc )
{
    if (!svc)
        return wine_dbg_sprintf( "(null)" );
    return wine_dbg_sprintf( "{ %s %#x }", debugstr_BTH_LE_UUID( &svc->ServiceUuid ), svc->AttributeHandle );
}

HRESULT WINAPI BluetoothGATTGetServices( HANDLE le_device, USHORT count, BTH_LE_GATT_SERVICE *buf,
                                         USHORT *actual, ULONG flags )
{
    struct winebth_le_device_get_gatt_services_params *services;
    DWORD size, bytes;
    HRESULT hr;

    TRACE( "(%p, %u, %p, %p, %#lx)\n", le_device, count, buf, actual, flags );

    if (!actual)
        return E_POINTER;

    if (flags || !!buf != !!count)
        return E_INVALIDARG;

    size = offsetof( struct winebth_le_device_get_gatt_services_params, services[count] );
    if (!(services = calloc( 1, size )))
        return HRESULT_FROM_WIN32( ERROR_NO_SYSTEM_RESOURCES );
    if (!gatt_ioctl( le_device, IOCTL_WINEBTH_LE_DEVICE_GET_GATT_SERVICES, NULL, 0, services, size, &bytes ) && GetLastError() != ERROR_MORE_DATA)
    {
        DWORD error = GetLastError();
        free( services );
        return HRESULT_FROM_WIN32( error );
    }

    hr = gatt_list_result( buf, count, actual, services->services, services->count, bytes,
                           offsetof( struct winebth_le_device_get_gatt_services_params, services ), sizeof( *buf ) );
    free( services );
    return hr;
}

HRESULT WINAPI BluetoothGATTGetCharacteristics( HANDLE device, BTH_LE_GATT_SERVICE *service, USHORT count,
                                                BTH_LE_GATT_CHARACTERISTIC *buf, USHORT *actual, ULONG flags )
{
    struct winebth_le_device_get_gatt_characteristics_params *chars;
    DWORD size, bytes;
    HRESULT hr;

    TRACE( "(%p, %s, %u, %p, %p, %#lx)\n", device, debugstr_BTH_LE_GATT_SERVICE( service ), count, buf, actual, flags );

    if (!actual)
        return E_POINTER;

    if (flags || !!buf != !!count)
         return E_INVALIDARG;

    size = offsetof( struct winebth_le_device_get_gatt_characteristics_params, characteristics[count] );
    chars = calloc( 1, size );
    if (!chars)
        return HRESULT_FROM_WIN32( ERROR_NO_SYSTEM_RESOURCES );
    if (service)
        chars->service = *service;
    if (!gatt_ioctl( device, IOCTL_WINEBTH_LE_DEVICE_GET_GATT_CHARACTERISTICS, chars, size, chars,
                          size, &bytes ) && GetLastError() != ERROR_MORE_DATA)
    {
        DWORD error = GetLastError();
        free( chars );
        return HRESULT_FROM_WIN32( error );
    }

    hr = gatt_list_result( buf, count, actual, chars->characteristics, chars->count, bytes,
                           offsetof( struct winebth_le_device_get_gatt_characteristics_params, characteristics ), sizeof( *buf ) );
    free( chars );
    return hr;
}

HRESULT WINAPI BluetoothGATTGetCharacteristicValue( HANDLE device, BTH_LE_GATT_CHARACTERISTIC *chrc, ULONG size,
                                                    BTH_LE_GATT_CHARACTERISTIC_VALUE *val, USHORT *actual, ULONG flags )
{
    BYTE buffer[offsetof( struct winebth_gatt_service_read_characterisitic_value_params, buf ) +
                BTH_LE_ATT_MAX_VALUE_SIZE] = {0};
    struct winebth_gatt_service_read_characterisitic_value_params *params = (void *)buffer;
    DWORD bytes, needed, err;

    TRACE( "(%p, %p, %lu, %p, %p, %#lx)\n", device, chrc, size, val, actual, flags );

    if (!device || device == INVALID_HANDLE_VALUE)
        return E_HANDLE;
    if (!chrc || (!size && !actual) || (size && size < sizeof( *val )) ||
        !IS_BLUETOOTH_GATT_FLAG_VALID( flags ) ||
        ((flags & BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE) && (flags & BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_CACHE)))
        return E_INVALIDARG;
    if (size && !val)
        return E_POINTER;

    /* Fetch the entire ATT value even on a size query. The wire length
     * excludes DataSize, while the public buffer length includes it. */
    params->from_device = !!(flags & BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE);
    params->from_cache = !!(flags & BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_CACHE);
    params->encrypted = !!(flags & BLUETOOTH_GATT_FLAG_CONNECTION_ENCRYPTED);
    params->authenticated = !!(flags & BLUETOOTH_GATT_FLAG_CONNECTION_AUTHENTICATED);
    params->uuid = chrc->CharacteristicUuid;
    params->handle = chrc->AttributeHandle;
    if (!gatt_ioctl( device, IOCTL_WINEBTH_GATT_SERVICE_READ_CHARACTERISITIC_VALUE, params, sizeof( *params ),
                      params, sizeof( buffer ), &bytes ))
    {
        err = GetLastError();
        return HRESULT_FROM_WIN32( err == ERROR_PRIVILEGE_NOT_HELD ? ERROR_INVALID_ACCESS : err );
    }
    if (params->size > BTH_LE_ATT_MAX_VALUE_SIZE ||
        bytes < offsetof( struct winebth_gatt_service_read_characterisitic_value_params, buf[params->size] ))
        return HRESULT_FROM_WIN32( ERROR_INVALID_DATA );
    needed = max( offsetof( BTH_LE_GATT_CHARACTERISTIC_VALUE, Data[params->size] ), sizeof( *val ) );
    if (actual)
        *actual = needed;
    if (!val)
        return HRESULT_FROM_WIN32( ERROR_MORE_DATA );
    if (size < needed)
        return HRESULT_FROM_WIN32( ERROR_INVALID_USER_BUFFER );
    val->DataSize = params->size;
    memcpy( val->Data, params->buf, params->size );
    return S_OK;
}
