
#include "k32_vista.h"

/* Necessary for locale.c NT6+ build */
UNICODE_STRING BaseWindowsSystemDirectory;

/* From wine locale.c */
extern void init_locale(HMODULE module);

BOOL
WINAPI
DllMain(HANDLE hDll,
        DWORD dwReason,
        LPVOID lpReserved)
{
    HMODULE hPinned;

    /* For now, there isn't much to do */
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hDll);
        /* The locale code opens registry keys and maps language tables that it
         * never gives back. It is meant for a DLL that stays loaded, so do that. */
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCWSTR)hDll,
                           &hPinned);
        init_locale(hDll);
    }
    return TRUE;
}
