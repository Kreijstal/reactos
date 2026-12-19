/*
 * COPYRIGHT:            See COPYING in the top level directory
 * PROJECT:              ReactOS kernel
 * FILE:                 lib/opengl32/icdload.c
 * PURPOSE:              OpenGL32 lib, ICD dll loader
 */

#include "opengl32.h"

#include <winreg.h>
#include <d3dkmthk.h>

WINE_DEFAULT_DEBUG_CHANNEL(opengl32);

/* based off https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/gallium/frontends/wgl/gldrv.h */
typedef struct
{
    ULONG Version;                    /*!< Driver interface version */
    ULONG DriverVersion;              /*!< Driver version */
    WCHAR DriverName[MAX_PATH + 1];   /*!< Driver name */
} Drv_Opengl_Info, *pDrv_Opengl_Info;

#ifndef OPENGL_GETINFO_DRVNAME
#define OPENGL_GETINFO_DRVNAME 0
#endif

/*
 * <d3dkmthk.h> hides the adapter type behind a DXGKDDI_INTERFACE_VERSION gate of WIN8
 * while the tree targets Vista, so the parts of it this file reads are spelled out,
 * the way gdi32_vista does for the structures it needs.
 */
#if (DXGKDDI_INTERFACE_VERSION < DXGKDDI_INTERFACE_VERSION_WIN8)

#define KMTQAITYPE_ADAPTERTYPE 15

typedef struct _D3DKMT_ADAPTERTYPE
{
    union
    {
        struct
        {
            UINT RenderSupported       : 1;
            UINT DisplaySupported      : 1;
            UINT SoftwareDevice        : 1;
            UINT PostDevice            : 1;
            UINT HybridDiscrete        : 1;
            UINT HybridIntegrated      : 1;
            UINT IndirectDisplayDevice : 1;
            UINT Reserved              : 25;
        };
        UINT Value;
    };
} D3DKMT_ADAPTERTYPE;

typedef struct _D3DKMT_ADAPTERINFO
{
    D3DKMT_HANDLE hAdapter;
    LUID          AdapterLuid;
    ULONG         NumOfSources;
    BOOL          bPrecisePresentRegionsPreferred;
} D3DKMT_ADAPTERINFO;

typedef struct _D3DKMT_ENUMADAPTERS2
{
    ULONG               NumAdapters;
    D3DKMT_ADAPTERINFO* pAdapters;
} D3DKMT_ENUMADAPTERS2;

#endif

typedef enum
{
    OGL_CD_NOT_QUERIED,
    OGL_CD_NONE,
    OGL_CD_ROSSWI,
    OGL_CD_CUSTOM_ICD
} CUSTOM_DRIVER_STATE;

static CRITICAL_SECTION icdload_cs = {NULL, -1, 0, 0, 0, 0};
static struct ICD_Data* ICD_Data_List = NULL;
static const WCHAR OpenGLDrivers_Key[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\OpenGLDrivers";
static const WCHAR CustomDrivers_Key[] = L"SOFTWARE\\ReactOS\\OpenGL";
static Drv_Opengl_Info CustomDrvInfo;
static CUSTOM_DRIVER_STATE CustomDriverState = OGL_CD_NOT_QUERIED;

static void APIENTRY wglSetCurrentValue(PVOID value)
{
    IntSetCurrentICDPrivate(value);
}

static PVOID APIENTRY wglGetCurrentValue()
{
    return IntGetCurrentICDPrivate();
}

static DHGLRC APIENTRY wglGetDHGLRC(struct wgl_context* context)
{
    return context->dhglrc;
}

/*
 * WDDM ICDs are found through the display adapter (D3DKMT) instead of the
 * OPENGL_GETINFO escape of XDDM display drivers. The D3DKMT thunks are
 * resolved at runtime, because gdi32 only exports them for NT6+ targets.
 */
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_OPENADAPTERFROMHDC)(D3DKMT_OPENADAPTERFROMHDC *);
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_QUERYADAPTERINFO)(const D3DKMT_QUERYADAPTERINFO *);
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_CLOSEADAPTER)(const D3DKMT_CLOSEADAPTER *);
typedef NTSTATUS (APIENTRY *PFN_D3DKMT_ENUMADAPTERS2)(D3DKMT_ENUMADAPTERS2 *);

static PFN_D3DKMT_OPENADAPTERFROMHDC pD3DKMTOpenAdapterFromHdc;
static PFN_D3DKMT_QUERYADAPTERINFO pD3DKMTQueryAdapterInfo;
static PFN_D3DKMT_CLOSEADAPTER pD3DKMTCloseAdapter;
static PFN_D3DKMT_ENUMADAPTERS2 pD3DKMTEnumAdapters2;

static BOOL
IntResolveD3dkmt(void)
{
    HMODULE hGdi32;

    if (pD3DKMTOpenAdapterFromHdc)
        return TRUE;

    hGdi32 = GetModuleHandleW(L"gdi32.dll");
    if (!hGdi32)
        return FALSE;

    /* Racing threads store the same values; the open routine is stored
     * last because it says the other two are there. */
    pD3DKMTQueryAdapterInfo = (PFN_D3DKMT_QUERYADAPTERINFO)GetProcAddress(hGdi32, "D3DKMTQueryAdapterInfo");
    pD3DKMTCloseAdapter = (PFN_D3DKMT_CLOSEADAPTER)GetProcAddress(hGdi32, "D3DKMTCloseAdapter");
    if (!pD3DKMTQueryAdapterInfo || !pD3DKMTCloseAdapter)
        return FALSE;
    /* Only needed on a hybrid system, so it may be missing */
    pD3DKMTEnumAdapters2 = (PFN_D3DKMT_ENUMADAPTERS2)GetProcAddress(hGdi32, "D3DKMTEnumAdapters2");
    InterlockedExchangePointer((PVOID*)&pD3DKMTOpenAdapterFromHdc,
                               (PVOID)GetProcAddress(hGdi32, "D3DKMTOpenAdapterFromHdc"));
    return pD3DKMTOpenAdapterFromHdc != NULL;
}

/* Opens the WDDM adapter that drives the display of a DC */
static BOOL
IntOpenWddmAdapter(HDC hdc, D3DKMT_OPENADAPTERFROMHDC *OpenAdapter)
{
    NTSTATUS Status;

    if (!IntResolveD3dkmt())
        return FALSE;

    ZeroMemory(OpenAdapter, sizeof(*OpenAdapter));
    OpenAdapter->hDc = hdc;
    Status = pD3DKMTOpenAdapterFromHdc(OpenAdapter);
    if (!NT_SUCCESS(Status))
    {
        TRACE("D3DKMTOpenAdapterFromHdc(%p) failed: 0x%lx\n", hdc, Status);
        return FALSE;
    }

    return TRUE;
}

static VOID
IntCloseWddmAdapter(D3DKMT_HANDLE hAdapter)
{
    D3DKMT_CLOSEADAPTER CloseAdapter;

    CloseAdapter.hAdapter = hAdapter;
    pD3DKMTCloseAdapter(&CloseAdapter);
}

/*
 * Asks the WDDM display adapter of the DC for its OpenGL ICD
 * (the OpenGLDriverName/OpenGLVersion/OpenGLFlags values of the display driver).
 */
/**
 * @brief Reads an adapter's type, which says what part it plays on a hybrid system.
 *
 * @param hAdapter The adapter to ask.
 * @param pType Receives the type bits.
 *
 * @return TRUE when the adapter answered.
 */
static BOOL
IntGetAdapterType(D3DKMT_HANDLE hAdapter, D3DKMT_ADAPTERTYPE *pType)
{
    D3DKMT_QUERYADAPTERINFO QueryInfo;

    ZeroMemory(pType, sizeof(*pType));
    ZeroMemory(&QueryInfo, sizeof(QueryInfo));
    QueryInfo.hAdapter = hAdapter;
    QueryInfo.Type = KMTQAITYPE_ADAPTERTYPE;
    QueryInfo.pPrivateDriverData = pType;
    QueryInfo.PrivateDriverDataSize = sizeof(*pType);

    return NT_SUCCESS(pD3DKMTQueryAdapterInfo(&QueryInfo));
}

/**
 * @brief Finds the adapter that renders for a display driven by another one.
 *
 * On a hybrid system the panel hangs off the integrated adapter, or off no adapter at
 * all when the display is indirect, while the OpenGL driver belongs to the discrete one.
 * Rendering has to follow the driver, so the display's adapter is swapped for its
 * partner here.
 *
 * @param DisplayType The type of the adapter the device context sits on.
 * @param phAdapter Receives the adapter to render with, left alone when there is none.
 *
 * @return TRUE when another adapter took over.
 */
static BOOL
IntGetHybridRenderAdapter(D3DKMT_ADAPTERTYPE DisplayType, D3DKMT_HANDLE *phAdapter)
{
    D3DKMT_ENUMADAPTERS2 Enum;
    D3DKMT_ADAPTERTYPE Type;
    ULONG Index, Chosen = 0;
    BOOL Found = FALSE;

    if (!pD3DKMTEnumAdapters2)
        return FALSE;

    ZeroMemory(&Enum, sizeof(Enum));
    if (!NT_SUCCESS(pD3DKMTEnumAdapters2(&Enum)) || (Enum.NumAdapters == 0))
        return FALSE;

    Enum.pAdapters = HeapAlloc(GetProcessHeap(), 0,
                               Enum.NumAdapters * sizeof(D3DKMT_ADAPTERINFO));
    if (!Enum.pAdapters)
        return FALSE;

    if (!NT_SUCCESS(pD3DKMTEnumAdapters2(&Enum)))
    {
        HeapFree(GetProcessHeap(), 0, Enum.pAdapters);
        return FALSE;
    }

    for (Index = 0; Index < Enum.NumAdapters; Index++)
    {
        if (!IntGetAdapterType(Enum.pAdapters[Index].hAdapter, &Type))
            continue;

        /* An indirect display is driven by whichever adapter the firmware posted */
        if (DisplayType.IndirectDisplayDevice ? Type.PostDevice : Type.HybridDiscrete)
        {
            Chosen = Index;
            Found = TRUE;
            break;
        }
    }

    if (Found)
    {
        TRACE("Rendering on adapter %lu rather than the one driving the display.\n", Chosen);

        IntCloseWddmAdapter(*phAdapter);
        *phAdapter = Enum.pAdapters[Chosen].hAdapter;
        Enum.pAdapters[Chosen].hAdapter = 0;
    }

    /* Every adapter the enumeration opened and nobody kept */
    for (Index = 0; Index < Enum.NumAdapters; Index++)
    {
        if (Enum.pAdapters[Index].hAdapter != 0)
            IntCloseWddmAdapter(Enum.pAdapters[Index].hAdapter);
    }

    HeapFree(GetProcessHeap(), 0, Enum.pAdapters);

    return Found;
}

static BOOL
IntGetWddmIcdInfo(HDC hdc, pDrv_Opengl_Info pDrvInfo, DWORD *pFlags)
{
    D3DKMT_OPENADAPTERFROMHDC OpenAdapter;
    D3DKMT_QUERYADAPTERINFO QueryInfo;
    D3DKMT_OPENGLINFO OpenGlInfo;
    D3DKMT_ADAPTERTYPE AdapterType;
    NTSTATUS Status;

    if (!IntOpenWddmAdapter(hdc, &OpenAdapter))
        return FALSE;

    /* The adapter driving the display is not always the one holding the OpenGL driver */
    if (IntGetAdapterType(OpenAdapter.hAdapter, &AdapterType) &&
        (AdapterType.HybridIntegrated || AdapterType.IndirectDisplayDevice))
    {
        IntGetHybridRenderAdapter(AdapterType, &OpenAdapter.hAdapter);
    }

    ZeroMemory(&OpenGlInfo, sizeof(OpenGlInfo));
    QueryInfo.hAdapter = OpenAdapter.hAdapter;
    QueryInfo.Type = KMTQAITYPE_UMOPENGLINFO;
    QueryInfo.pPrivateDriverData = &OpenGlInfo;
    QueryInfo.PrivateDriverDataSize = sizeof(OpenGlInfo);
    Status = pD3DKMTQueryAdapterInfo(&QueryInfo);
    IntCloseWddmAdapter(OpenAdapter.hAdapter);

    if (!NT_SUCCESS(Status))
    {
        TRACE("No OpenGL ICD for the WDDM adapter of %p: 0x%lx\n", hdc, Status);
        return FALSE;
    }

    OpenGlInfo.UmdOpenGlIcdFileName[ARRAYSIZE(OpenGlInfo.UmdOpenGlIcdFileName) - 1] = UNICODE_NULL;
    if (OpenGlInfo.UmdOpenGlIcdFileName[0] == UNICODE_NULL ||
        wcslen(OpenGlInfo.UmdOpenGlIcdFileName) >= ARRAYSIZE(pDrvInfo->DriverName))
    {
        ERR("Invalid OpenGL ICD name from the WDDM adapter\n");
        return FALSE;
    }

    if (OpenGlInfo.UmdOpenGlIcdFileName[0] == D3DKMT_COMPONENTIZED_INDICATOR)
    {
        FIXME("Componentized OpenGL ICD %S is not supported\n", OpenGlInfo.UmdOpenGlIcdFileName);
        return FALSE;
    }

    ZeroMemory(pDrvInfo, sizeof(*pDrvInfo));
    pDrvInfo->Version = OpenGlInfo.Version;
    pDrvInfo->DriverVersion = OpenGlInfo.Version;
    wcscpy(pDrvInfo->DriverName, OpenGlInfo.UmdOpenGlIcdFileName);
    *pFlags = OpenGlInfo.Flags;

    TRACE("WDDM OpenGL ICD %S, Version %lu, Flags 0x%lx\n",
          pDrvInfo->DriverName, OpenGlInfo.Version, OpenGlInfo.Flags);
    return TRUE;
}

/*
 * Callbacks the system passes to WDDM ICDs after the three classic ones
 * (see the WGLCALLBACKS order documented in Mesa's gldrv.h).
 */
typedef struct _PRESENTBUFFERSCB
{
    UINT nVersion;
    UINT syncType;
    LUID luidAdapter;
    LPVOID pPrivData;
    RECT updateRect;
} PRESENTBUFFERSCB, *LPPRESENTBUFFERSCB;

static BOOL APIENTRY
wglPresentBuffersCallback(HDC hdc, LPPRESENTBUFFERSCB pData)
{
    /* There is no redirection (composition) surface to present into:
     * the ICD has to present to the window itself. */
    FIXME("(%p, %p) unsupported\n", hdc, pData);
    return FALSE;
}

static VOID APIENTRY
wglGetAdapterLuidCallback(HDC hdc, LUID *pLuid)
{
    D3DKMT_OPENADAPTERFROMHDC OpenAdapter;

    if (!pLuid)
        return;

    ZeroMemory(pLuid, sizeof(*pLuid));
    if (!IntOpenWddmAdapter(hdc, &OpenAdapter))
        return;

    *pLuid = OpenAdapter.AdapterLuid;
    IntCloseWddmAdapter(OpenAdapter.hAdapter);
}

static BOOL APIENTRY
wglCheckFullscreenSupportCallback(HDC hdc, PVOID pArgs)
{
    TRACE("(%p, %p)\n", hdc, pArgs);
    return FALSE;
}

static BOOL APIENTRY
wglPresentToRedirectionSurfaceCallback(HDC hdc, PVOID pArgs)
{
    FIXME("(%p, %p) unsupported\n", hdc, pArgs);
    return FALSE;
}

static BOOL APIENTRY
wglSubmitPresentToRedirectionSurfaceCallback(HDC hdc, PVOID pArgs)
{
    FIXME("(%p, %p) unsupported\n", hdc, pArgs);
    return FALSE;
}

/* GDI entry points (win32k) */
extern INT APIENTRY GdiDescribePixelFormat(HDC hdc, INT ipfd, UINT cjpfd, PPIXELFORMATDESCRIPTOR ppfd);
extern BOOL APIENTRY GdiSetPixelFormat(HDC hdc, INT ipfd);
extern BOOL APIENTRY GdiSwapBuffers(HDC hdc);

/* Retrieves the ICD data (driver version + relevant DLL entry points) for a device context */
struct ICD_Data* IntGetIcdData(HDC hdc)
{
    int ret;
    DWORD dwInput, dwValueType, Version, DriverVersion, Flags;
    Drv_Opengl_Info DrvInfo;
    pDrv_Opengl_Info pDrvInfo;
    struct ICD_Data* data;
    HKEY OglKey = NULL;
    HKEY DrvKey, CustomKey;
    WCHAR DllName[MAX_PATH];
    BOOL (WINAPI *DrvValidateVersion)(DWORD);
    void (WINAPI *DrvSetCallbackProcs)(int nProcs, PROC* pProcs);
    BOOL IsWddmIcd = FALSE;

    /* The following code is ReactOS specific and allows us to easily load an arbitrary ICD:
     * It checks HKCU\Software\ReactOS\OpenGL for a custom ICD and will always load it
     * no matter what driver the DC is associated with. It can also force using the
     * built-in Software Implementation*/
    if(CustomDriverState == OGL_CD_NOT_QUERIED)
    {
        /* Only do this once so there's not any significant performance penalty */
        CustomDriverState = OGL_CD_NONE;
        memset(&CustomDrvInfo, 0, sizeof(Drv_Opengl_Info));

        ret = RegOpenKeyExW(HKEY_CURRENT_USER, CustomDrivers_Key, 0, KEY_READ, &CustomKey);
        if(ret != ERROR_SUCCESS)
            goto custom_end;

        dwInput = sizeof(CustomDrvInfo.DriverName);
        ret = RegQueryValueExW(CustomKey, L"", 0, &dwValueType, (LPBYTE)CustomDrvInfo.DriverName, &dwInput);
        /* Closed once: a second close could hit a handle reused since */
        RegCloseKey(CustomKey);

        if((ret != ERROR_SUCCESS) || (dwValueType != REG_SZ) || !wcslen(CustomDrvInfo.DriverName))
            goto custom_end;

        if(!_wcsicmp(CustomDrvInfo.DriverName, L"ReactOS Software Implementation"))
        {
            /* Always announce the fact that we're forcing ROSSWI */
            ERR("Forcing ReactOS Software Implementation\n");
            CustomDriverState = OGL_CD_ROSSWI;
            return NULL;
        }

        ret = RegOpenKeyExW(HKEY_LOCAL_MACHINE, OpenGLDrivers_Key, 0, KEY_READ, &OglKey);
        if(ret != ERROR_SUCCESS)
            goto custom_end;

        ret = RegOpenKeyExW(OglKey, CustomDrvInfo.DriverName, 0, KEY_READ, &DrvKey);
        RegCloseKey(OglKey);
        if(ret != ERROR_SUCCESS)
            goto custom_end;

        dwInput = sizeof(CustomDrvInfo.Version);
        ret = RegQueryValueExW(DrvKey, L"Version", 0, &dwValueType, (LPBYTE)&CustomDrvInfo.Version, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_DWORD))
        {
            RegCloseKey(DrvKey);
            goto custom_end;
        }

        dwInput = sizeof(CustomDrvInfo.DriverVersion);
        ret = RegQueryValueExW(DrvKey, L"DriverVersion", 0, &dwValueType, (LPBYTE)&CustomDrvInfo.DriverVersion, &dwInput);
        RegCloseKey(DrvKey);
        CustomDriverState = OGL_CD_CUSTOM_ICD;

        /* Always announce the fact that we're overriding the default driver */
        ERR("Overriding the default OGL ICD with %S\n", CustomDrvInfo.DriverName);

custom_end:
        ;
    }

    /* If there's a custom ICD or ROSSWI was requested use it, otherwise proceed as usual */
    if(CustomDriverState == OGL_CD_CUSTOM_ICD)
    {
        pDrvInfo = &CustomDrvInfo;
    }
    else if(CustomDriverState == OGL_CD_ROSSWI)
    {
        return NULL;
    }
    else if(IntGetWddmIcdInfo(hdc, &DrvInfo, &Flags))
    {
        /* The WDDM display adapter names the ICD DLL itself */
        IsWddmIcd = TRUE;
        pDrvInfo = &DrvInfo;
    }
    else
    {
        /* First, see if the driver supports this */
        dwInput = OPENGL_GETINFO;
        ret = ExtEscape(hdc, QUERYESCSUPPORT, sizeof(DWORD), (LPCSTR)&dwInput, 0, NULL);

        /* Driver doesn't support opengl */
        if(ret <= 0)
            return NULL;

        /* Query for the ICD DLL name and version */
        dwInput = OPENGL_GETINFO_DRVNAME;
        ret = ExtEscape(hdc, OPENGL_GETINFO, sizeof(DWORD), (LPCSTR)&dwInput, sizeof(DrvInfo), (LPSTR)&DrvInfo);

        if(ret <= 0)
        {
            ERR("Driver claims to support OPENGL_GETINFO escape code, but doesn't. ret: %X\n", ret);
            return NULL;
        }

        pDrvInfo = &DrvInfo;
    }

    /* Protect the list while we are loading*/
    EnterCriticalSection(&icdload_cs);

    /* Search for it in the list of already loaded modules */
    data = ICD_Data_List;
    while(data)
    {
        if(!_wcsicmp(data->DriverName, pDrvInfo->DriverName))
        {
            /* Found it */
            TRACE("Found already loaded %p.\n", data);
            LeaveCriticalSection(&icdload_cs);
            return data;
        }
        data = data->next;
    }

    if(IsWddmIcd)
    {
        wcscpy(DllName, pDrvInfo->DriverName);
        Version = pDrvInfo->Version;
        DriverVersion = pDrvInfo->DriverVersion;
        TRACE("DLL name is %S, Version %lx, Flags %lx.\n", DllName, Version, Flags);
        goto load;
    }

    /* It was still not loaded, look for it in the registry */
    ret = RegOpenKeyExW(HKEY_LOCAL_MACHINE, OpenGLDrivers_Key, 0, KEY_READ, &OglKey);
    if(ret != ERROR_SUCCESS)
    {
        ERR("Failed to open the OpenGLDrivers key.\n");
        goto end;
    }
    ret = RegOpenKeyExW(OglKey, pDrvInfo->DriverName, 0, KEY_READ, &DrvKey);
    if(ret != ERROR_SUCCESS)
    {
        /* Some driver installer just provide the DLL name, like the Matrox G400 */
        TRACE("No driver subkey for %S, trying to get DLL name directly.\n", pDrvInfo->DriverName);
        dwInput = sizeof(DllName);
        ret = RegQueryValueExW(OglKey, pDrvInfo->DriverName, 0, &dwValueType, (LPBYTE)DllName, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_SZ))
        {
            ERR("Unable to get ICD DLL name!\n");
            RegCloseKey(OglKey);
            goto end;
        }
        Version = DriverVersion = Flags = 0;
        TRACE("DLL name is %S.\n", DllName);
    }
    else
    {
        /* The driver have a subkey for the ICD */
        TRACE("Querying details from registry for %S.\n", pDrvInfo->DriverName);
        dwInput = sizeof(DllName);
        ret = RegQueryValueExW(DrvKey, L"Dll", 0, &dwValueType, (LPBYTE)DllName, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_SZ))
        {
            ERR("Unable to get ICD DLL name!.\n");
            RegCloseKey(DrvKey);
            RegCloseKey(OglKey);
            goto end;
        }

        dwInput = sizeof(Version);
        ret = RegQueryValueExW(DrvKey, L"Version", 0, &dwValueType, (LPBYTE)&Version, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_DWORD))
        {
            WARN("No version in driver subkey\n");
        }
        else if(Version != pDrvInfo->Version)
        {
            ERR("Version mismatch between registry (%lu) and display driver (%lu).\n", Version, pDrvInfo->Version);
            RegCloseKey(DrvKey);
            RegCloseKey(OglKey);
            goto end;
        }

        dwInput = sizeof(DriverVersion);
        ret = RegQueryValueExW(DrvKey, L"DriverVersion", 0, &dwValueType, (LPBYTE)&DriverVersion, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_DWORD))
        {
            WARN("No driver version in driver subkey\n");
        }
        else if(DriverVersion != pDrvInfo->DriverVersion)
        {
            ERR("Driver version mismatch between registry (%lu) and display driver (%lu).\n", DriverVersion, pDrvInfo->DriverVersion);
            RegCloseKey(DrvKey);
            RegCloseKey(OglKey);
            goto end;
        }

        dwInput = sizeof(Flags);
        ret = RegQueryValueExW(DrvKey, L"Flags", 0, &dwValueType, (LPBYTE)&Flags, &dwInput);
        if((ret != ERROR_SUCCESS) || (dwValueType != REG_DWORD))
        {
            WARN("No driver version in driver subkey\n");
            Flags = 0;
        }

        /* We're done */
        RegCloseKey(DrvKey);
        TRACE("DLL name is %S, Version %lx, DriverVersion %lx, Flags %lx.\n", DllName, Version, DriverVersion, Flags);
    }
    /* No need for this anymore */
    RegCloseKey(OglKey);

load:
    /* So far so good, allocate data */
    data = HeapAlloc(GetProcessHeap(), 0, sizeof(*data));
    if(!data)
    {
        ERR("Unable to allocate ICD data!\n");
        goto end;
    }

    /* Load the library */
    data->hModule = LoadLibraryW(DllName);
    if(!data->hModule)
    {
        ERR("Could not load the ICD DLL: %S.\n", DllName);
        HeapFree(GetProcessHeap(), 0, data);
        data = NULL;
        goto end;
    }

    /*
     * Validate version, if needed.
     * Some drivers (at least VBOX), initialize stuff upon this call.
     */
    DrvValidateVersion = (void*)GetProcAddress(data->hModule, "DrvValidateVersion");
    if(DrvValidateVersion)
    {
        if(!DrvValidateVersion(pDrvInfo->DriverVersion))
        {
            ERR("DrvValidateVersion failed!.\n");
            goto fail;
        }
    }

    /* Pass the callbacks */
    DrvSetCallbackProcs = (void*)GetProcAddress(data->hModule, "DrvSetCallbackProcs");
    if(DrvSetCallbackProcs)
    {
        PROC callbacks[] = {
            (PROC)wglSetCurrentValue,
            (PROC)wglGetCurrentValue,
            (PROC)wglGetDHGLRC,
            NULL,
            (PROC)wglPresentBuffersCallback,
            (PROC)wglGetAdapterLuidCallback,
            (PROC)wglCheckFullscreenSupportCallback,
            (PROC)wglPresentToRedirectionSurfaceCallback,
            (PROC)wglSubmitPresentToRedirectionSurfaceCallback};
        /* WDDM ICDs get the WDDM callbacks, XDDM ICDs the classic three */
        DrvSetCallbackProcs(IsWddmIcd ? ARRAYSIZE(callbacks) : 3, callbacks);
    }

    /* Get the DLL exports */
#define DRV_LOAD(x) do                                  \
{                                                       \
    data->x = (void*)GetProcAddress(data->hModule, #x); \
    if(!data->x) {                                      \
        ERR("%S lacks " #x "!\n", DllName);             \
        goto fail;                                      \
    }                                                   \
} while(0)
    DRV_LOAD(DrvCopyContext);
    DRV_LOAD(DrvCreateContext);
    DRV_LOAD(DrvCreateLayerContext);
    DRV_LOAD(DrvDeleteContext);
    DRV_LOAD(DrvDescribeLayerPlane);
    DRV_LOAD(DrvDescribePixelFormat);
    DRV_LOAD(DrvGetLayerPaletteEntries);
    DRV_LOAD(DrvGetProcAddress);
    DRV_LOAD(DrvReleaseContext);
    DRV_LOAD(DrvRealizeLayerPalette);
    DRV_LOAD(DrvSetContext);
    DRV_LOAD(DrvSetLayerPaletteEntries);
    DRV_LOAD(DrvSetPixelFormat);
    DRV_LOAD(DrvShareLists);
    DRV_LOAD(DrvSwapBuffers);
    DRV_LOAD(DrvSwapLayerBuffers);
#undef DRV_LOAD

    /* Let's see if GDI should handle this instead of the ICD DLL */
    // FIXME: maybe there is a better way
    if (GdiDescribePixelFormat(hdc, 0, 0, NULL) != 0)
    {
        /* GDI knows what to do with that. Override */
        TRACE("Forwarding WGL calls to win32k!\n");
        data->DrvDescribePixelFormat = GdiDescribePixelFormat;
        data->DrvSetPixelFormat = GdiSetPixelFormat;
        data->DrvSwapBuffers = GdiSwapBuffers;
    }

    /* Copy the DriverName */
    wcscpy(data->DriverName, pDrvInfo->DriverName);

    /* Push the list */
    data->next = ICD_Data_List;
    ICD_Data_List = data;

    TRACE("Returning %p.\n", data);
    TRACE("ICD driver %S (%S) successfully loaded.\n", pDrvInfo->DriverName, DllName);

end:
    /* Unlock and return */
    LeaveCriticalSection(&icdload_cs);
    return data;

fail:
    LeaveCriticalSection(&icdload_cs);
    FreeLibrary(data->hModule);
    HeapFree(GetProcessHeap(), 0, data);
    return NULL;
}

void IntDeleteAllICDs(void)
{
    struct ICD_Data* data;

    EnterCriticalSection(&icdload_cs);

    while (ICD_Data_List != NULL)
    {
        data = ICD_Data_List;
        ICD_Data_List = data->next;

        FreeLibrary(data->hModule);
        HeapFree(GetProcessHeap(), 0, data);
    }
}
