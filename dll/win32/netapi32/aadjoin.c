/*
 * PROJECT:     ReactOS NetAPI DLL
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Azure AD join information
 */

#include <stdarg.h>
#include <windef.h>
#include <winbase.h>
#include <winerror.h>
#include <lmcons.h>
#include <lmjoin.h>
#include <wine/debug.h>

WINE_DEFAULT_DEBUG_CHANNEL(netapi32);

/*
 * ReactOS cannot join a device to Azure AD, so the device is not joined,
 * which the function reports as success with no join information.
 */
HRESULT
WINAPI
NetGetAadJoinInformation(
    _In_opt_ LPCWSTR pcszTenantId,
    _Outptr_result_maybenull_ PDSREG_JOIN_INFO *ppJoinInfo)
{
    TRACE("NetGetAadJoinInformation(%s %p)\n", debugstr_w(pcszTenantId), ppJoinInfo);

    if (!ppJoinInfo)
        return E_POINTER;

    *ppJoinInfo = NULL;
    return S_OK;
}

/* NetGetAadJoinInformation hands out no join information to free */
VOID
WINAPI
NetFreeAadJoinInformation(
    _In_opt_ PDSREG_JOIN_INFO pJoinInfo)
{
    TRACE("NetFreeAadJoinInformation(%p)\n", pJoinInfo);
}
