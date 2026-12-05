/*
 * IApplicationAssociationRegistration implementation
 *
 * Copyright 2012 Detlef Riekenberg
 * Copyright 2012 Nikolay Sivov for CodeWeavers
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

#include <wine/config.h>

#include <stdio.h>

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#define COBJMACROS

#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wine/debug.h>

WINE_DEFAULT_DEBUG_CHANNEL(shell);

typedef struct
{
    IApplicationAssociationRegistration IApplicationAssociationRegistration_iface;
    LONG ref;
} IApplicationAssociationRegistrationImpl;

static inline IApplicationAssociationRegistrationImpl *impl_from_IApplicationAssociationRegistration(IApplicationAssociationRegistration *iface)
{
    return CONTAINING_RECORD(iface, IApplicationAssociationRegistrationImpl, IApplicationAssociationRegistration_iface);
}

static HRESULT WINAPI ApplicationAssociationRegistration_QueryInterface(
                        IApplicationAssociationRegistration *iface, REFIID riid, LPVOID *ppv)
{
    IApplicationAssociationRegistrationImpl *This = impl_from_IApplicationAssociationRegistration(iface);

    TRACE("(%p, %s, %p)\n", This, debugstr_guid(riid), ppv);

    if (ppv == NULL)
        return E_POINTER;

    if (IsEqualGUID(&IID_IUnknown, riid) ||
        IsEqualGUID(&IID_IApplicationAssociationRegistration, riid))
    {
        *ppv = &This->IApplicationAssociationRegistration_iface;
        IApplicationAssociationRegistration_AddRef(iface);
        return S_OK;
    }

    *ppv = NULL;
    FIXME("(%p)->(%s %p) interface not supported\n", This, debugstr_guid(riid), ppv);
    return E_NOINTERFACE;
}

static ULONG WINAPI ApplicationAssociationRegistration_AddRef(IApplicationAssociationRegistration *iface)
{
    IApplicationAssociationRegistrationImpl *This = impl_from_IApplicationAssociationRegistration(iface);
    return InterlockedIncrement(&This->ref);
}

static ULONG WINAPI ApplicationAssociationRegistration_Release(IApplicationAssociationRegistration *iface)
{
    IApplicationAssociationRegistrationImpl *This = impl_from_IApplicationAssociationRegistration(iface);
    ULONG ref = InterlockedDecrement(&This->ref);

    if (!ref)
        HeapFree(GetProcessHeap(), 0, This);
    return ref;
}

/* The REG_SZ value Value of Key\SubKey, allocated with CoTaskMemAlloc */
static HRESULT GetAssociationString(HKEY Key, LPCWSTR SubKey, LPCWSTR Value, LPWSTR *Association)
{
    DWORD Type, Size = 0;
    LSTATUS ret;

    ret = RegGetValueW(Key, SubKey, Value, RRF_RT_REG_SZ, &Type, NULL, &Size);
    if (ret != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
    *Association = CoTaskMemAlloc(Size);
    if (!*Association)
        return E_OUTOFMEMORY;
    ret = RegGetValueW(Key, SubKey, Value, RRF_RT_REG_SZ, &Type, *Association, &Size);
    if (ret != ERROR_SUCCESS)
    {
        CoTaskMemFree(*Association);
        *Association = NULL;
        return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
    }
    return S_OK;
}

static HRESULT WINAPI ApplicationAssociationRegistration_QueryCurrentDefault(IApplicationAssociationRegistration *iface,
                                                                             LPCWSTR query, ASSOCIATIONTYPE type,
                                                                             ASSOCIATIONLEVEL level, LPWSTR *association)
{
    IApplicationAssociationRegistrationImpl *This = impl_from_IApplicationAssociationRegistration(iface);
    WCHAR path[MAX_PATH];
    HKEY hkey;
    HRESULT hr;

    TRACE("(%p)->(%s, %d, %d, %p)\n", This, debugstr_w(query), type, level, association);

    if (!association)
        return E_INVALIDARG;
    *association = NULL;

    if (!query || ((type == AT_URLPROTOCOL || type == AT_FILEEXTENSION) && !query[0]))
        return E_INVALIDARG;
    if (type == AT_FILEEXTENSION && query[0] != L'.')
        return E_INVALIDARG;

    if (type == AT_FILEEXTENSION)
    {
        /* The user's choice, else the class the extension maps to */
        if (level != AL_MACHINE &&
            RegOpenKeyExW(HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts",
                          0, KEY_READ, &hkey) == ERROR_SUCCESS)
        {
            _snwprintf(path, ARRAYSIZE(path), L"%.200s\\UserChoice", query);
            hr = GetAssociationString(hkey, path, L"Progid", association);
            RegCloseKey(hkey);
            if (SUCCEEDED(hr))
                return hr;
        }
        if (RegOpenKeyExW(HKEY_CLASSES_ROOT, query, 0, KEY_READ, &hkey) != ERROR_SUCCESS)
            return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
        hr = GetAssociationString(hkey, NULL, NULL, association);
        RegCloseKey(hkey);
        return hr;
    }

    if (type == AT_URLPROTOCOL)
        _snwprintf(path, ARRAYSIZE(path), L"UrlAssociations\\%.200s\\UserChoice", query);
    else if (type == AT_MIMETYPE)
        _snwprintf(path, ARRAYSIZE(path), L"MIMEAssociations\\%.200s\\UserChoice", query);
    else
    {
        WARN("Unsupported type (%d).\n", type);
        return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
    }
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\Shell\\Associations",
                      0, KEY_READ, &hkey) != ERROR_SUCCESS)
    {
        return HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION);
    }
    hr = GetAssociationString(hkey, path, L"Progid", association);
    RegCloseKey(hkey);
    return hr;
}

static HRESULT WINAPI ApplicationAssociationRegistration_QueryAppIsDefault(IApplicationAssociationRegistration *This,
                                                                           LPCWSTR query, ASSOCIATIONTYPE type,
                                                                           ASSOCIATIONLEVEL level, LPCWSTR appname,
                                                                           BOOL *is_default)
{
    FIXME("(%p)->(%s, %d, %d, %s, %p)\n", This, debugstr_w(query), type, level, debugstr_w(appname), is_default);
    return E_NOTIMPL;
}

static HRESULT WINAPI ApplicationAssociationRegistration_QueryAppIsDefaultAll(IApplicationAssociationRegistration *This,
                                                                              ASSOCIATIONLEVEL level, LPCWSTR appname,
                                                                              BOOL *is_default)
{
    FIXME("(%p)->(%d, %s, %p)\n", This, level, debugstr_w(appname), is_default);
    return E_NOTIMPL;
}

static HRESULT WINAPI ApplicationAssociationRegistration_SetAppAsDefault(IApplicationAssociationRegistration *This,
                                                                         LPCWSTR appname, LPCWSTR set,
                                                                         ASSOCIATIONTYPE set_type)
{
    FIXME("(%p)->(%s, %s, %d)\n", This, debugstr_w(appname), debugstr_w(set), set_type);
    return E_NOTIMPL;
}

static HRESULT WINAPI ApplicationAssociationRegistration_SetAppAsDefaultAll(IApplicationAssociationRegistration *This,
                                                                            LPCWSTR appname)
{
    FIXME("(%p)->(%s)\n", This, debugstr_w(appname));
    return E_NOTIMPL;
}

static HRESULT WINAPI ApplicationAssociationRegistration_ClearUserAssociations(IApplicationAssociationRegistration *This)
{
    FIXME("(%p)\n", This);
    return E_NOTIMPL;
}

static const IApplicationAssociationRegistrationVtbl IApplicationAssociationRegistration_vtbl =
{
    ApplicationAssociationRegistration_QueryInterface,
    ApplicationAssociationRegistration_AddRef,
    ApplicationAssociationRegistration_Release,
    ApplicationAssociationRegistration_QueryCurrentDefault,
    ApplicationAssociationRegistration_QueryAppIsDefault,
    ApplicationAssociationRegistration_QueryAppIsDefaultAll,
    ApplicationAssociationRegistration_SetAppAsDefault,
    ApplicationAssociationRegistration_SetAppAsDefaultAll,
    ApplicationAssociationRegistration_ClearUserAssociations
};

/*************************************************************************
 * SHCreateAssociationRegistration [SHELL32.@]
 */
HRESULT WINAPI SHCreateAssociationRegistration(REFIID riid, LPVOID *ppv)
{
    IApplicationAssociationRegistrationImpl *This;
    HRESULT hr;

    TRACE("(%s, %p)\n", debugstr_guid(riid), ppv);

    if (!ppv)
        return E_POINTER;
    *ppv = NULL;

    This = HeapAlloc(GetProcessHeap(), 0, sizeof(*This));
    if (!This)
        return E_OUTOFMEMORY;
    This->IApplicationAssociationRegistration_iface.lpVtbl = &IApplicationAssociationRegistration_vtbl;
    This->ref = 1;

    hr = IApplicationAssociationRegistration_QueryInterface(&This->IApplicationAssociationRegistration_iface, riid, ppv);
    IApplicationAssociationRegistration_Release(&This->IApplicationAssociationRegistration_iface);
    return hr;
}
