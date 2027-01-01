/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS WinSock 2 API
 * FILE:        dll/win32/ws2_32/src/dllmain.c
 * PURPOSE:     DLL Entrypoint
 * PROGRAMMER:  Alex Ionescu (alex@relsoft.net)
 */

/*
 * BUGS:
 *       - GetAddrInfoW is completely IPv4 hacked and has some dirty code.
 *       - LookupNodeByAddr is missing some IPv6 support.
 */

/* INCLUDES ******************************************************************/

#include <ws2_32.h>

/* DATA **********************************************************************/

HANDLE WsSockHeap;
HINSTANCE WsDllHandle;
DWORD WsDllProcessId;
DWORD GlobalTlsIndex = TLS_OUT_OF_INDEXES;

/* FUNCTIONS *****************************************************************/

#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
BOOL
APIENTRY
Ws2HelpDllMain(
    HANDLE hModule,
    DWORD  dwReason,
    LPVOID lpReserved);
#endif

BOOL
APIENTRY
DllMain(HANDLE hModule,
        DWORD dwReason,
        LPVOID lpReserved)
{
    PWSPROCESS WsProcess;

#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
    /* Initialize ws2help. At the end it goes last, since our cleanup uses it */
    if (dwReason != DLL_PROCESS_DETACH &&
        !Ws2HelpDllMain(hModule, dwReason, lpReserved))
    {
        /* Should never happen */
        ASSERT(FALSE);
        return FALSE;
    }
#endif

    /* Main Entrypoint */
    switch (dwReason)
    {
        case DLL_PROCESS_ATTACH:
            if ((WsDllHandle) && (WsDllProcessId == GetCurrentProcessId()))
                break;

            /* Save DLL Handle */
            WsDllHandle = hModule;
            WsDllProcessId = GetCurrentProcessId();

            /* Get Global Heap */
            WsSockHeap = GetProcessHeap();

            /* TLS Allocation */
            if (GlobalTlsIndex == TLS_OUT_OF_INDEXES)
            {
                GlobalTlsIndex = TlsAlloc();
                if (GlobalTlsIndex == TLS_OUT_OF_INDEXES)
                {
                    return FALSE;
                }
            }

            /* Initialize some critical sections */
            WsCreateStartupSynchronization();
            WsAsyncGlobalInitialize();
            WsAddrInfoExInitialize();
            WsRasInitializeAutodial();
            break;

        case DLL_THREAD_ATTACH:
            break;

        case DLL_THREAD_DETACH:
            /* Destroy the attached Winsock Thread */
            WsThreadDestroyCurrentThread();
            break;

        case DLL_PROCESS_DETACH:
            /* Make sure we were initialized */
            if (!WsDllHandle) break;

            /* Check if this was a FreeLibrary call (ie: not process cleanup).
             * At process end the other threads are gone, maybe with our locks. */
            if (!lpReserved)
            {
                /* Destroy the thread which is exiting */
                WsThreadDestroyCurrentThread();

                /* Check if we have a process and destroy it */
                WsProcess = WsGetProcess();
                if (WsProcess) WsProcDelete(WsProcess);

                /* Cleanup the Thread and Socket managers */
                WsThreadCleanup();
                WsSockCleanup();

                /* Cleanup critical sections */
                WsDestroyStartupSynchronization();
                WsAsyncGlobalTerminate();
                WsAddrInfoExTerminate();

                /* Free the TLS Index */
                TlsFree(GlobalTlsIndex);
                GlobalTlsIndex = TLS_OUT_OF_INDEXES;

                /* Cleanup RAS auto-dial helper */
                WsRasUninitializeAutodial();
            }

            /* Clear our handle */
            WsDllHandle = NULL;
            WsDllProcessId = 0;

#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_VISTA)
            Ws2HelpDllMain(hModule, dwReason, lpReserved);
#endif
            break;
    }

    /* Return to OS */
    return TRUE;
}

/*
 * @implemented
 */
INT
WSAAPI
WSAGetLastError(VOID)
{
    /* Let the Windows Function do the work */
    return GetLastError();
}

/*
 * @implemented
 */
VOID
WSAAPI
WSASetLastError(IN INT iError)
{
    /* Let the Windows Function do the work */
    SetLastError(iError);
}
