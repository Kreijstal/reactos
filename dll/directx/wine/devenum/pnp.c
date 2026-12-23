/*
 * PROJECT:     ReactOS Device Enumerator
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Monikers of Plug and Play devices, "@device:pnp:<device path>"
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The kernel streaming devices are in the categories by their device
 * interfaces. The properties of such a moniker are the values in the registry
 * key of the interface, where the INF of the driver put them. The CLSID is
 * the one of the kernel streaming proxy, ksproxy.ax.
 */

#include "devenum_private.h"
#include <setupapi.h>

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(devenum);

static const GUID category_capture =
    {0x65e8773d, 0x8f56, 0x11d0, {0xa3, 0xb9, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}}; /* KSCATEGORY_CAPTURE */
static const GUID category_video =
    {0x6994ad05, 0x93ef, 0x11d0, {0xa3, 0xcc, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}}; /* KSCATEGORY_VIDEO */

/* Which device interfaces belong to a category */
static void get_interface_class(const GUID *category, GUID *class, const GUID **alias)
{
    if (IsEqualGUID(category, &CLSID_VideoInputDeviceCategory))
    {
        /* sound cards are capture devices, too */
        *class = category_capture;
        *alias = &category_video;
    }
    else
    {
        /* most of the kernel streaming categories are both */
        *class = *category;
        *alias = NULL;
    }
}

HDEVINFO pnp_enum_create(const GUID *category)
{
    const GUID *alias;
    GUID class;
    HDEVINFO set;

    get_interface_class(category, &class, &alias);
    set = SetupDiGetClassDevsW(&class, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    return set == INVALID_HANDLE_VALUE ? NULL : set;
}

/* Gets the path of the next device; FALSE if there is none */
BOOL pnp_enum_next(HDEVINFO set, const GUID *category, DWORD *index, WCHAR **path)
{
    SP_DEVICE_INTERFACE_DATA iface = { sizeof(iface) }, other = { sizeof(other) };
    SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail;
    const GUID *alias;
    DWORD size;
    GUID class;

    if (!set)
        return FALSE;

    get_interface_class(category, &class, &alias);

    while (SetupDiEnumDeviceInterfaces(set, NULL, &class, *index, &iface))
    {
        ++*index;

        if (!(iface.Flags & SPINT_ACTIVE))
            continue;
        if (alias && !SetupDiGetDeviceInterfaceAlias(set, &iface, alias, &other))
            continue;

        SetupDiGetDeviceInterfaceDetailW(set, &iface, NULL, 0, &size, NULL);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !(detail = malloc(size)))
            continue;

        detail->cbSize = sizeof(*detail);
        if (SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, size, NULL, NULL))
        {
            if (path)
                *path = wcsdup(detail->DevicePath);
            free(detail);
            return TRUE;
        }
        free(detail);
    }

    return FALSE;
}

LONG pnp_open_key(const WCHAR *path, REGSAM access, HKEY *key)
{
    SP_DEVICE_INTERFACE_DATA iface = { sizeof(iface) };
    LONG ret = ERROR_SUCCESS;
    HDEVINFO set;

    if ((set = SetupDiCreateDeviceInfoList(NULL, NULL)) == INVALID_HANDLE_VALUE)
        return GetLastError();

    if (!SetupDiOpenDeviceInterfaceW(set, path, 0, &iface) ||
        (*key = SetupDiOpenDeviceInterfaceRegKey(set, &iface, 0, access)) == INVALID_HANDLE_VALUE)
    {
        ret = GetLastError();
        TRACE("no key for %s, error %lu\n", debugstr_w(path), ret);
    }

    SetupDiDestroyDeviceInfoList(set);
    return ret;
}
