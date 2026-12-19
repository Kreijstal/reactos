/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The ICD that the display driver names is registered and draws
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * A display driver names its OpenGL ICD in the OPENGL_GETINFO escape, and
 * opengl32 loads the Dll of the OpenGLDrivers key of that name. The key is
 * not a shared one: a 32-bit process under WoW64 reads it in the 32-bit view
 * (Wow6432Node) and loads a 32-bit DLL from SysWOW64, so an ICD has to be
 * there for both bitnesses or a 32-bit process draws in software.
 *
 * When the display driver names no ICD (a VGA or VBE display), the ICD the
 * image registers in the native view is tested through opengl32's own
 * override, HKCU\Software\ReactOS\OpenGL, which ReactOS reads once per
 * process before it asks the display driver.
 */

#include <windows.h>
#include <wingdi.h>
#include <GL/gl.h>
#include <stdio.h>

#include "wine/test.h"

#define OPENGL_GETINFO 4353

/* The generic implementation of opengl32 */
static const char GenericVendor[] = "Brian Paul & ReactOS Developers";

/* The ICD opengl32 loads whatever the display driver names (ReactOS only) */
static const WCHAR OverrideKey[] = L"Software\\ReactOS\\OpenGL";

typedef struct
{
    ULONG Version;
    ULONG DriverVersion;
    WCHAR DriverName[MAX_PATH + 1];
} OPENGL_INFO;

static void
Test_DriverIcd(void)
{
    static const WCHAR Drivers[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\OpenGLDrivers\\";
    PIXELFORMATDESCRIPTOR pfd = {0}, actual;
    WCHAR KeyName[MAX_PATH + ARRAYSIZE(Drivers)], Dll[MAX_PATH];
    DWORD Query, Type, Size;
    OPENGL_INFO Info;
    const char *Vendor, *Renderer;
    HMODULE hDll;
    HGLRC hglrc;
    HKEY hKey;
    HWND hwnd;
    HDC hdc;
    LONG Error;
    int Format, Ret;
    BOOL Override = FALSE;

    hwnd = CreateWindowExW(0, L"STATIC", L"icd", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                           100, 100, 200, 150, NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowExW failed (%lu)\n", GetLastError());
    if (!hwnd)
        return;
    hdc = GetDC(hwnd);

    /* The display driver answers, whether it supports the escape or not
       (a 32-bit process under WoW64 used to get the NTSTATUS of a missing
       thunk) */
    Query = OPENGL_GETINFO;
    Ret = ExtEscape(hdc, QUERYESCSUPPORT, sizeof(Query), (LPCSTR)&Query, 0, NULL);
    ok(Ret == 0 || Ret == 1, "QUERYESCSUPPORT(OPENGL_GETINFO) returned %d\n", Ret);

    Query = 0; /* OPENGL_GETINFO_DRVNAME */
    ZeroMemory(&Info, sizeof(Info));
    if (ExtEscape(hdc, OPENGL_GETINFO, sizeof(Query), (LPCSTR)&Query, sizeof(Info), (LPSTR)&Info) > 0 &&
        Info.DriverName[0])
    {
        trace("The display driver names ICD '%ls'\n", Info.DriverName);
    }
    else
    {
        /* RosMesa, if the image has it natively */
        lstrcpyW(KeyName, Drivers);
        lstrcatW(KeyName, L"RosMesa");
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY,
                          &hKey) != ERROR_SUCCESS)
        {
            skip("The display driver names no ICD, and there is no native RosMesa\n");
            goto Cleanup;
        }
        RegCloseKey(hKey);
        Error = RegCreateKeyExW(HKEY_CURRENT_USER, OverrideKey, 0, NULL, 0, KEY_SET_VALUE, NULL,
                                &hKey, NULL);
        ok(Error == ERROR_SUCCESS, "RegCreateKeyExW(%ls) returned %ld\n", OverrideKey, Error);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Error = RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE *)L"RosMesa", sizeof(L"RosMesa"));
        RegCloseKey(hKey);
        ok(Error == ERROR_SUCCESS, "RegSetValueExW returned %ld\n", Error);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Override = TRUE;
        lstrcpyW(Info.DriverName, L"RosMesa");
        trace("The display driver names no ICD: testing the native RosMesa\n");
    }

    /* It is registered in the view of this process */
    lstrcpyW(KeyName, Drivers);
    lstrcatW(KeyName, Info.DriverName);
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_QUERY_VALUE, &hKey);
    ok(Error == ERROR_SUCCESS, "RegOpenKeyExW(%ls) returned %ld\n", KeyName, Error);
    if (Error != ERROR_SUCCESS)
        goto Cleanup;
    Size = sizeof(Dll) - sizeof(WCHAR);
    Error = RegQueryValueExW(hKey, L"Dll", NULL, &Type, (BYTE *)Dll, &Size);
    RegCloseKey(hKey);
    ok(Error == ERROR_SUCCESS && Type == REG_SZ, "Dll: error %ld, type %lu\n", Error, Type);
    if (Error != ERROR_SUCCESS)
        goto Cleanup;
    Dll[Size / sizeof(WCHAR)] = 0;

    /* Its DLL loads in this process */
    hDll = LoadLibraryW(Dll);
    ok(hDll != NULL, "LoadLibraryW(%ls) failed (%lu)\n", Dll, GetLastError());
    if (!hDll)
        goto Cleanup;
    ok(GetProcAddress(hDll, "DrvSetContext") != NULL, "%ls has no DrvSetContext\n", Dll);

    /* And it draws, not the generic implementation */
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    pfd.iLayerType = PFD_MAIN_PLANE;
    Format = DescribePixelFormat(hdc, 1, sizeof(actual), &actual);
    trace("%d pixel formats, the first: flags 0x%lx, type %u, %u color bits\n", Format,
          actual.dwFlags, actual.iPixelType, actual.cColorBits);
    Format = ChoosePixelFormat(hdc, &pfd);
    ok(Format > 0, "ChoosePixelFormat failed (%lu)\n", GetLastError());
    if (Format > 0 && DescribePixelFormat(hdc, Format, sizeof(actual), &actual))
    {
        ok(!(actual.dwFlags & PFD_GENERIC_FORMAT), "Format %d is the generic one (flags 0x%lx)\n",
           Format, actual.dwFlags);
        ok(SetPixelFormat(hdc, Format, &actual), "SetPixelFormat failed\n");
        hglrc = wglCreateContext(hdc);
        ok(hglrc != NULL, "wglCreateContext failed (%lu)\n", GetLastError());
        if (hglrc && wglMakeCurrent(hdc, hglrc))
        {
            Vendor = (const char *)glGetString(GL_VENDOR);
            Renderer = (const char *)glGetString(GL_RENDERER);
            trace("GL_VENDOR '%s', GL_RENDERER '%s'\n", Vendor ? Vendor : "(null)",
                  Renderer ? Renderer : "(null)");
            ok(Vendor && strcmp(Vendor, GenericVendor) != 0,
               "The generic implementation draws, not ICD '%ls'\n", Info.DriverName);
            glClearColor(0.0f, 0.5f, 1.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glFinish();
            ok(SwapBuffers(hdc), "SwapBuffers failed\n");
            wglMakeCurrent(NULL, NULL);
        }
        else
        {
            ok(0, "wglMakeCurrent failed (%lu)\n", GetLastError());
        }
        if (hglrc)
            wglDeleteContext(hglrc);
    }
    FreeLibrary(hDll);

Cleanup:
    if (Override)
        RegDeleteKeyW(HKEY_CURRENT_USER, OverrideKey);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

/* opengl32 reads the override once per process: each case gets its own */
static void
RunChild(const char *Mode)
{
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    char **argv, CommandLine[MAX_PATH + 32];

    winetest_get_mainargs(&argv);
    sprintf(CommandLine, "\"%s\" icd %s", argv[0], Mode);
    if (CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        winetest_wait_child_process(pi.hProcess);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    else
    {
        ok(0, "Cannot start the child (%lu)\n", GetLastError());
    }
}

/*
 * The Bochs display of QEMU and Bochs has no GPU. Like uefifb it names
 * RosMesa, which draws with softpipe there: a real OpenGL 3.3 for what
 * needs more than the generic 1.1 (wined3d, and so Direct3D).
 */
static void
Test_BochsDisplay(void)
{
    DISPLAY_DEVICEW Device = { sizeof(Device) };
    PIXELFORMATDESCRIPTOR pfd = {0};
    DWORD Query = 0; /* OPENGL_GETINFO_DRVNAME */
    OPENGL_INFO Info = {0};
    const char *Version;
    int Major = 0, Minor = 0, Format;
    HGLRC hglrc;
    HKEY hKey;
    HWND hwnd;
    HDC hdc;

    if (!EnumDisplayDevicesW(NULL, 0, &Device, 0) ||
        !wcsstr(Device.DeviceID, L"VEN_1234&DEV_1111"))
    {
        skip("The first display is not a Bochs one ('%ls')\n", Device.DeviceID);
        return;
    }
    if (RegOpenKeyExW(HKEY_CURRENT_USER, OverrideKey, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegCloseKey(hKey);
        skip("The ICD override is set\n");
        return;
    }

    hwnd = CreateWindowExW(0, L"STATIC", L"icd", WS_POPUP | WS_VISIBLE, 100, 100, 64, 64,
                           NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowExW failed (%lu)\n", GetLastError());
    if (!hwnd)
        return;
    hdc = GetDC(hwnd);

    ok(ExtEscape(hdc, OPENGL_GETINFO, sizeof(Query), (LPCSTR)&Query, sizeof(Info), (LPSTR)&Info) > 0,
       "OPENGL_GETINFO failed\n");
    ok(!wcscmp(Info.DriverName, L"RosMesa"), "The display names ICD '%ls', not RosMesa\n",
       Info.DriverName);

    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    Format = ChoosePixelFormat(hdc, &pfd);
    if (Format > 0 && SetPixelFormat(hdc, Format, &pfd) && (hglrc = wglCreateContext(hdc)) != NULL)
    {
        if (wglMakeCurrent(hdc, hglrc))
        {
            Version = (const char *)glGetString(GL_VERSION);
            trace("GL_VERSION '%s', GL_RENDERER '%s'\n", Version ? Version : "(null)",
                  (const char *)glGetString(GL_RENDERER));
            if (Version)
                sscanf(Version, "%d.%d", &Major, &Minor);
            ok(Major > 3 || (Major == 3 && Minor >= 3), "OpenGL %d.%d, not 3.3 or newer\n",
               Major, Minor);
            wglMakeCurrent(NULL, NULL);
        }
        else
        {
            ok(0, "wglMakeCurrent failed (%lu)\n", GetLastError());
        }
        wglDeleteContext(hglrc);
    }
    else
    {
        ok(0, "No OpenGL context (%lu)\n", GetLastError());
    }

    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

/*
 * The override is read by the first OpenGL call of a process. When that is
 * also the first use of HKEY_LOCAL_MACHINE in the process, the HKLM handle
 * advapi32 opens then must survive it: opengl32 used to close the override
 * key twice, the second time closing whatever handle had taken its value,
 * which was HKLM's. Then the ICD was not found and nothing in the process
 * could open an HKLM key any more. A child process does exactly that.
 */
static void
Test_OverrideChild(void)
{
    PIXELFORMATDESCRIPTOR pfd = {0};
    const char *Vendor = NULL;
    HGLRC hglrc;
    HWND hwnd;
    HDC hdc;
    HKEY hKey;
    LONG Error;
    int Format;

    hwnd = CreateWindowExW(0, L"STATIC", L"icd", WS_POPUP | WS_VISIBLE, 100, 100, 64, 64,
                           NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowExW failed (%lu)\n", GetLastError());
    if (!hwnd)
        return;
    hdc = GetDC(hwnd);
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    Format = ChoosePixelFormat(hdc, &pfd);
    ok(Format > 0, "ChoosePixelFormat failed (%lu)\n", GetLastError());
    if (Format > 0 && SetPixelFormat(hdc, Format, &pfd) && (hglrc = wglCreateContext(hdc)) != NULL)
    {
        if (wglMakeCurrent(hdc, hglrc))
        {
            Vendor = (const char *)glGetString(GL_VENDOR);
            trace("GL_VENDOR '%s'\n", Vendor ? Vendor : "(null)");
            ok(Vendor && strcmp(Vendor, GenericVendor) != 0,
               "The generic implementation draws, not the override\n");
            wglMakeCurrent(NULL, NULL);
        }
        wglDeleteContext(hglrc);
    }
    else
    {
        ok(0, "No OpenGL context (%lu)\n", GetLastError());
    }

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_READ, &hKey);
    ok(Error == ERROR_SUCCESS, "HKEY_LOCAL_MACHINE is gone: RegOpenKeyExW returned %ld\n", Error);
    if (Error == ERROR_SUCCESS)
        RegCloseKey(hKey);

    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

static void
Test_OverrideFirstHklmUse(void)
{
    static const WCHAR RosMesaKey[] =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\OpenGLDrivers\\RosMesa";
    HKEY hKey;
    LONG Error;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, RosMesaKey, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
    {
        skip("There is no RosMesa ICD\n");
        return;
    }
    RegCloseKey(hKey);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, OverrideKey, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegCloseKey(hKey);
        skip("The ICD override is set already\n");
        return;
    }

    Error = RegCreateKeyExW(HKEY_CURRENT_USER, OverrideKey, 0, NULL, 0, KEY_SET_VALUE, NULL,
                            &hKey, NULL);
    ok(Error == ERROR_SUCCESS, "RegCreateKeyExW(%ls) returned %ld\n", OverrideKey, Error);
    if (Error != ERROR_SUCCESS)
        return;
    Error = RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE *)L"RosMesa", sizeof(L"RosMesa"));
    RegCloseKey(hKey);
    ok(Error == ERROR_SUCCESS, "RegSetValueExW returned %ld\n", Error);

    if (Error == ERROR_SUCCESS)
        RunChild("override");

    RegDeleteKeyW(HKEY_CURRENT_USER, OverrideKey);
}

START_TEST(icd)
{
    char **argv;

    if (winetest_get_mainargs(&argv) >= 3)
    {
        if (!strcmp(argv[2], "override"))
            Test_OverrideChild();
        else if (!strcmp(argv[2], "bochs"))
            Test_BochsDisplay();
        return;
    }
    RunChild("bochs");
    Test_DriverIcd();
    Test_OverrideFirstHklmUse();
}
