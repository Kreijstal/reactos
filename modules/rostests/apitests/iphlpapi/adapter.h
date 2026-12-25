#pragma once

#include <winreg.h>
#include <winuser.h>
#include <setupapi.h>

/* StateChange is DICS_ENABLE or DICS_DISABLE */
VOID
ChangeAdapterState(
    _In_ PCWSTR AdapterGuid,
    _In_ DWORD StateChange);
