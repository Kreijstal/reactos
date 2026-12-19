/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     wglMakeCurrent with a context that is current already
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Making the current context of a thread current on another DC binds it to
 * that DC, as on Windows: what it draws then goes to the window of that DC.
 * wined3d does this with each swap chain's window, so Direct3D frames went
 * to the window the context was first made current on.
 */

#include <windows.h>
#include <wingdi.h>
#include <GL/gl.h>
#include <wine/test.h>

#define WIDTH  64
#define HEIGHT 48

static HWND
CreateTestWindow(int x)
{
    WNDCLASSA Class = { 0 };
    HWND hWnd;

    Class.lpfnWndProc = DefWindowProcA;
    Class.hInstance = GetModuleHandleA(NULL);
    Class.hbrBackground = GetStockObject(BLACK_BRUSH);
    Class.lpszClassName = "opengl32_apitest_makecurrent";
    RegisterClassA(&Class);
    hWnd = CreateWindowExA(WS_EX_TOPMOST, Class.lpszClassName, "makecurrent", WS_POPUP | WS_VISIBLE,
                           x, 0, WIDTH, HEIGHT, NULL, NULL, Class.hInstance, NULL);
    UpdateWindow(hWnd);
    return hWnd;
}

static void
PumpMessages(void)
{
    MSG Msg;

    while (PeekMessageA(&Msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageA(&Msg);
}

static COLORREF
ScreenPixel(int x, int y)
{
    HDC hDC = GetDC(NULL);
    COLORREF Pixel = GetPixel(hDC, x, y);

    ReleaseDC(NULL, hDC);
    return Pixel;
}

static void
Draw(HDC hDC, float Red, float Green)
{
    glViewport(0, 0, WIDTH, HEIGHT);
    glClearColor(Red, Green, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ok(SwapBuffers(hDC), "SwapBuffers failed, error %lu\n", GetLastError());
    glFinish();
}

static DWORD WINAPI
OtherThread(LPVOID Param)
{
    HDC hDC = ((HDC *)Param)[0];
    HGLRC hRC = ((HGLRC *)Param)[1];
    BOOL Ret;

    SetLastError(0xdeadbeef);
    Ret = wglMakeCurrent(hDC, hRC);
    ok(!Ret, "wglMakeCurrent of another thread's context succeeded\n");
    ok(GetLastError() == ERROR_BUSY, "error %lu, not ERROR_BUSY\n", GetLastError());
    return 0;
}

START_TEST(makecurrent)
{
    PIXELFORMATDESCRIPTOR Pfd = { sizeof(Pfd), 1 };
    HWND hWnd1, hWnd2;
    HDC hDC1, hDC2;
    HGLRC hRC;
    PVOID Param[2];
    HANDLE hThread;
    int Format;

    hWnd1 = CreateTestWindow(0);
    hWnd2 = CreateTestWindow(2 * WIDTH);
    PumpMessages();
    hDC1 = GetDC(hWnd1);
    hDC2 = GetDC(hWnd2);

    Pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    Pfd.iPixelType = PFD_TYPE_RGBA;
    Pfd.cColorBits = 32;
    Format = ChoosePixelFormat(hDC1, &Pfd);
    ok(Format != 0, "ChoosePixelFormat failed\n");
    ok(SetPixelFormat(hDC1, Format, &Pfd), "SetPixelFormat(1) failed\n");
    ok(SetPixelFormat(hDC2, Format, &Pfd), "SetPixelFormat(2) failed\n");
    hRC = wglCreateContext(hDC1);
    ok(hRC != NULL, "wglCreateContext failed, error %lu\n", GetLastError());
    if (!hRC)
        goto Quit;

    /* Red into the first window */
    ok(wglMakeCurrent(hDC1, hRC), "wglMakeCurrent(1) failed\n");
    Draw(hDC1, 1.0f, 0.0f);

    /* The same context, current already: green into the second window */
    ok(wglMakeCurrent(hDC2, hRC), "wglMakeCurrent(2) failed\n");
    ok(wglGetCurrentDC() == hDC2, "current DC %p, not %p\n", wglGetCurrentDC(), hDC2);
    ok(wglGetCurrentContext() == hRC, "current context %p, not %p\n", wglGetCurrentContext(), hRC);
    Draw(hDC2, 0.0f, 1.0f);
    PumpMessages();
    Sleep(200);
    ok(ScreenPixel(2 * WIDTH + WIDTH / 2, HEIGHT / 2) == RGB(0, 255, 0),
       "second window 0x%06lx, not green\n", ScreenPixel(2 * WIDTH + WIDTH / 2, HEIGHT / 2));
    ok(ScreenPixel(WIDTH / 2, HEIGHT / 2) == RGB(255, 0, 0),
       "first window 0x%06lx, not red\n", ScreenPixel(WIDTH / 2, HEIGHT / 2));

    /* Once more on the same DC: nothing changes */
    ok(wglMakeCurrent(hDC2, hRC), "wglMakeCurrent(2) again failed\n");
    ok(wglGetCurrentDC() == hDC2, "current DC %p, not %p\n", wglGetCurrentDC(), hDC2);

    /* Still another thread's to take: busy */
    Param[0] = hDC1;
    Param[1] = hRC;
    hThread = CreateThread(NULL, 0, OtherThread, Param, 0, NULL);
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(hRC);
Quit:
    ReleaseDC(hWnd1, hDC1);
    ReleaseDC(hWnd2, hDC2);
    DestroyWindow(hWnd1);
    DestroyWindow(hWnd2);
}
