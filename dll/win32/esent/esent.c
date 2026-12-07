/*
 * PROJECT:     ReactOS ESENT compatibility library
 * LICENSE:     LGPL-2.1-or-later
 */
#include <windef.h>
#include <winbase.h>

LONG WINAPI JetGetSystemParameterW(ULONG_PTR Instance, ULONG_PTR Session,
                                   ULONG Parameter, ULONG_PTR *Value,
                                   WCHAR *String, ULONG StringBytes)
{
    UNREFERENCED_PARAMETER(Instance);
    UNREFERENCED_PARAMETER(Session);
    UNREFERENCED_PARAMETER(Parameter);
    UNREFERENCED_PARAMETER(Value);
    UNREFERENCED_PARAMETER(String);
    UNREFERENCED_PARAMETER(StringBytes);
    /* No ESE engine is available; let optional clients use their fallback. */
    return -1001; /* JET_errFeatureNotAvailable */
}
