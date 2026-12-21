/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hdcp.h"
#include <stdio.h>
#include <wchar.h>

typedef BOOL (WINAPI *GET_PROVIDER)(CAST_HDCP_V1 *);

int CastLoadProtection(CAST_PROTECTION *p, int sink)
{
#ifdef LOAD_LIBRARY_SEARCH_SYSTEM32
    static const WCHAR name[] = L"\\roscast_hdcp.dll";
    WCHAR path[MAX_PATH];
    GET_PROVIDER get;
    UINT n = GetSystemDirectoryW(path, ARRAYSIZE(path));
    /* No current-directory lookup, including for dependencies. */
    if (!n || n > ARRAYSIZE(path) - ARRAYSIZE(name))
        return 0;
    wcscpy(path + n, name);
    p->library = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (p->library)
    {
        get = (GET_PROVIDER)(void *)GetProcAddress(p->library, "RoscastGetHdcpV1");
        p->api.size = sizeof(p->api);
        if (get && get(&p->api) && p->api.size == sizeof(p->api) &&
            p->api.Open && p->api.Authenticate && p->api.Close &&
            (sink ? p->api.Receive != NULL : p->api.Send != NULL))
            return 1;
    }
#else
    /* Older loader targets cannot restrict dependency resolution. */
    (void)p;
    (void)sink;
#endif
    puts("HDCP requires a provisioned system provider. Projection refused.");
    return 0;
}

int CastAuthenticate(void *context, uint16_t port)
{
    CAST_PROTECTION *p = context;
    if (!p->session || !p->api.Authenticate(p->session, port, 10000))
    {
        puts("HDCP authentication failed. Projection refused.");
        return 0;
    }
    return 1;
}

void CastUnloadProtection(CAST_PROTECTION *p)
{
    if (p->session)
        p->api.Close(p->session);
    if (p->library)
        FreeLibrary(p->library);
}
