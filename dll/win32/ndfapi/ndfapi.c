/*
 * PROJECT:     ReactOS Network Diagnostics Framework
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Allow clients to detect unavailable network diagnostics.
 */
#include <windef.h>
#include <winerror.h>

HRESULT WINAPI NdfCreateWebIncident(LPCWSTR Url, HANDLE *Incident)
{
    if (!Incident) return E_POINTER;
    *Incident = NULL;
    if (!Url) return E_INVALIDARG;
    return E_NOTIMPL;
}

HRESULT WINAPI NdfCloseIncident(HANDLE Incident)
{
    return Incident ? E_NOTIMPL : E_INVALIDARG;
}

HRESULT WINAPI NdfExecuteDiagnosis(HANDLE Incident, HWND Parent)
{
    UNREFERENCED_PARAMETER(Parent);
    return Incident ? E_NOTIMPL : E_INVALIDARG;
}
