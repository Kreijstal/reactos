/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that opengl32 finds the OpenGL ICD of a WDDM display adapter
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * On a WDDM display opengl32 asks the adapter behind the DC for its ICD
 * (D3DKMTOpenAdapterFromHdc, D3DKMTQueryAdapterInfo(KMTQAITYPE_UMOPENGLINFO),
 * which reports the display driver's OpenGLDriverName), loads it and passes
 * it the WDDM callbacks after the three classic ones (GetAdapterLuid is the
 * sixth).  The test names its own ICD (wddmicd.dll) as softgpu's
 * OpenGLDriverName and checks what opengl32 did with it.  It skips when the
 * display is not driven by softgpu.
 */

#define WIN32_NO_STATUS
#include <windows.h>
#include <ntstatus.h>
#include <wingdi.h>
#include <winreg.h>
#include <d3dkmthk.h>

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#include "wine/test.h"
#include "wddmicd/wddmicd.h"

static const WCHAR SoftGpuKey[] = L"SYSTEM\\CurrentControlSet\\Services\\softgpu";

typedef NTSTATUS (APIENTRY *PFN_OPENADAPTERFROMHDC)(D3DKMT_OPENADAPTERFROMHDC *);
typedef NTSTATUS (APIENTRY *PFN_CLOSEADAPTER)(const D3DKMT_CLOSEADAPTER *);

static BOOL
GetAdapterLuidOfDc(HDC hdc, LUID *Luid)
{
    HMODULE hGdi32 = GetModuleHandleW(L"gdi32.dll");
    PFN_OPENADAPTERFROMHDC pOpen = (PFN_OPENADAPTERFROMHDC)GetProcAddress(hGdi32, "D3DKMTOpenAdapterFromHdc");
    PFN_CLOSEADAPTER pClose = (PFN_CLOSEADAPTER)GetProcAddress(hGdi32, "D3DKMTCloseAdapter");
    D3DKMT_OPENADAPTERFROMHDC Open;
    D3DKMT_CLOSEADAPTER Close;

    if (!pOpen || !pClose)
        return FALSE;
    ZeroMemory(&Open, sizeof(Open));
    Open.hDc = hdc;
    if (!NT_SUCCESS(pOpen(&Open)))
        return FALSE;
    *Luid = Open.AdapterLuid;
    Close.hAdapter = Open.hAdapter;
    pClose(&Close);
    return TRUE;
}

START_TEST(wddm_icd)
{
    WCHAR IcdPath[MAX_PATH + 1];
    PFN_WDDMICD_GETSTATE pGetState;
    PFN_WDDMICD_GETADAPTERLUID pGetAdapterLuid;
    PIXELFORMATDESCRIPTOR pfd;
    WDDMICD_STATE State;
    LUID AdapterLuid, IcdLuid;
    HMODULE hIcd;
    HKEY hKey;
    HWND hwnd;
    HDC hdc;
    DWORD Len;
    LONG Error;
    INT Count;

    hwnd = CreateWindowW(L"STATIC", L"wddm_icd", WS_POPUP | WS_VISIBLE, 0, 0, 64, 64,
                         NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindow failed: %lu\n", GetLastError());
    if (!hwnd)
        return;
    hdc = GetDC(hwnd);

    if (!GetAdapterLuidOfDc(hdc, &AdapterLuid))
    {
        skip("no WDDM adapter behind the display\n");
        goto Cleanup;
    }

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, SoftGpuKey, 0, KEY_SET_VALUE, &hKey);
    if (Error != ERROR_SUCCESS)
    {
        skip("the display is not driven by softgpu (%ld)\n", Error);
        goto Cleanup;
    }

    /* Name our ICD, by full path, as the display driver's OpenGL ICD */
    Len = GetModuleFileNameW(NULL, IcdPath, MAX_PATH);
    ok(Len > 0 && Len < MAX_PATH, "GetModuleFileName returned %lu\n", Len);
    *(wcsrchr(IcdPath, L'\\') + 1) = UNICODE_NULL;
    wcscat(IcdPath, L"wddmicd.dll");
    Len = (DWORD)(wcslen(IcdPath) + 2) * sizeof(WCHAR);
    IcdPath[wcslen(IcdPath) + 1] = UNICODE_NULL; /* REG_MULTI_SZ */
    Error = RegSetValueExW(hKey, L"OpenGLDriverName", 0, REG_MULTI_SZ, (BYTE *)IcdPath, Len);
    ok(Error == ERROR_SUCCESS, "RegSetValueEx failed: %ld\n", Error);

    ok(GetModuleHandleW(L"wddmicd.dll") == NULL, "the test ICD is already loaded\n");

    /* The first pixel format query on the DC loads the ICD */
    ZeroMemory(&pfd, sizeof(pfd));
    Count = DescribePixelFormat(hdc, 1, sizeof(pfd), &pfd);
    ok(Count >= 1, "DescribePixelFormat returned %d\n", Count);

    RegDeleteValueW(hKey, L"OpenGLDriverName");
    RegCloseKey(hKey);

    hIcd = GetModuleHandleW(L"wddmicd.dll");
    ok(hIcd != NULL, "opengl32 did not load the ICD of the WDDM adapter\n");
    if (!hIcd)
        goto Cleanup;

    ok(pfd.cAuxBuffers == WDDMICD_PIXELFORMAT_MARKER && (pfd.dwFlags & PFD_SUPPORT_OPENGL),
       "pixel format 1 is not the ICD's (flags 0x%lx aux %u)\n", pfd.dwFlags, pfd.cAuxBuffers);

    pGetState = (PFN_WDDMICD_GETSTATE)GetProcAddress(hIcd, "WddmIcdGetState");
    pGetAdapterLuid = (PFN_WDDMICD_GETADAPTERLUID)GetProcAddress(hIcd, "WddmIcdGetAdapterLuid");
    ok(pGetState && pGetAdapterLuid, "the test ICD lacks its helpers\n");
    if (!pGetState || !pGetAdapterLuid)
        goto Cleanup;

    pGetState(&State);
    ok(State.ValidateVersionCalls == 1, "DrvValidateVersion called %lu times\n",
       State.ValidateVersionCalls);
    ok(State.SetCallbackProcsCalls == 1, "DrvSetCallbackProcs called %lu times\n",
       State.SetCallbackProcsCalls);
    ok(State.CallbackCount == 9, "a WDDM ICD got %d callbacks, expected 9\n", State.CallbackCount);
    ok(State.DescribePixelFormatCalls > 0, "DrvDescribePixelFormat was not called\n");

    ZeroMemory(&IcdLuid, sizeof(IcdLuid));
    ok(pGetAdapterLuid(hdc, &IcdLuid), "no GetAdapterLuid callback\n");
    ok(IcdLuid.LowPart == AdapterLuid.LowPart && IcdLuid.HighPart == AdapterLuid.HighPart,
       "GetAdapterLuid returned %08lx:%08lx, the adapter is %08lx:%08lx\n",
       IcdLuid.HighPart, IcdLuid.LowPart, AdapterLuid.HighPart, AdapterLuid.LowPart);

Cleanup:
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}
