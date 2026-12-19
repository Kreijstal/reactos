/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Present a Direct3D 11 swap chain to a window
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Clear the back buffer of a swap chain on a window, read it back, Present
 * it, and read the pixels of the screen under the window with GDI, for each
 * swap effect (the screen, not the window: with DWM a flip model swap chain
 * does not draw into the window's GDI surface). This is
 * what a browser compositor (ANGLE's Direct3D 11 renderer) does with the
 * adapter Direct3D renders with, on ReactOS the Basic Render Driver on the
 * GPU-less display.
 */

#define COBJMACROS
#include <apitest.h>
#include <d3d11.h>
#include <dxgi1_4.h>

#define WIDTH  64
#define HEIGHT 48

static const struct
{
    DXGI_SWAP_EFFECT Effect;
    UINT Buffers;
    const char *Name;
} Effects[] =
{
    { DXGI_SWAP_EFFECT_DISCARD,         1, "DISCARD" },
    { DXGI_SWAP_EFFECT_SEQUENTIAL,      1, "SEQUENTIAL" },
    { DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL, 2, "FLIP_SEQUENTIAL" },
    { DXGI_SWAP_EFFECT_FLIP_DISCARD,    2, "FLIP_DISCARD" },
};

static HWND
CreateTestWindow(void)
{
    WNDCLASSW Class = { 0 };
    RECT Rect = { 0, 0, WIDTH, HEIGHT };
    HWND hWnd;

    Class.lpfnWndProc = DefWindowProcW;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.lpszClassName = L"dxgi_apitest_present";
    RegisterClassW(&Class);
    AdjustWindowRect(&Rect, WS_POPUP, FALSE);
    hWnd = CreateWindowExW(WS_EX_TOPMOST, Class.lpszClassName, L"present", WS_POPUP | WS_VISIBLE,
                           0, 0, Rect.right - Rect.left, Rect.bottom - Rect.top,
                           NULL, NULL, Class.hInstance, NULL);
    UpdateWindow(hWnd);
    return hWnd;
}

static void
PumpMessages(void)
{
    MSG Msg;

    while (PeekMessageW(&Msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&Msg);
}

/* Read back pixel (x, y) of a texture through a staging copy */
static DWORD
ReadTexel(ID3D11Device *Device, ID3D11DeviceContext *Context, ID3D11Texture2D *Texture, UINT x, UINT y)
{
    D3D11_TEXTURE2D_DESC Desc;
    D3D11_MAPPED_SUBRESOURCE Map;
    ID3D11Texture2D *Staging;
    DWORD Value = 0xdeadbeef;
    HRESULT hr;

    ID3D11Texture2D_GetDesc(Texture, &Desc);
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.BindFlags = 0;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Desc.MiscFlags = 0;
    hr = ID3D11Device_CreateTexture2D(Device, &Desc, NULL, &Staging);
    ok(hr == S_OK, "CreateTexture2D(staging) returned 0x%lx\n", hr);
    if (FAILED(hr))
        return Value;
    ID3D11DeviceContext_CopyResource(Context, (ID3D11Resource *)Staging, (ID3D11Resource *)Texture);
    hr = ID3D11DeviceContext_Map(Context, (ID3D11Resource *)Staging, 0, D3D11_MAP_READ, 0, &Map);
    ok(hr == S_OK, "Map returned 0x%lx\n", hr);
    if (SUCCEEDED(hr))
    {
        Value = ((DWORD *)((BYTE *)Map.pData + y * Map.RowPitch))[x];
        ID3D11DeviceContext_Unmap(Context, (ID3D11Resource *)Staging, 0);
    }
    ID3D11Texture2D_Release(Staging);
    return Value;
}

static void
TestPresent(UINT Index)
{
    static const float Green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    DXGI_SWAP_CHAIN_DESC Desc = { 0 };
    IDXGISwapChain *SwapChain = NULL;
    ID3D11Device *Device = NULL;
    ID3D11DeviceContext *Context = NULL;
    ID3D11Texture2D *BackBuffer = NULL;
    ID3D11RenderTargetView *View = NULL;
    const char *Name = Effects[Index].Name;
    COLORREF Pixel;
    DWORD Start;
    DWORD Texel;
    HWND hWnd;
    HDC hDC;
    HRESULT hr;
    UINT i;

    hWnd = CreateTestWindow();
    ok(hWnd != NULL, "%s: CreateWindowEx failed\n", Name);
    if (!hWnd)
        return;
    PumpMessages();

    Desc.BufferDesc.Width = WIDTH;
    Desc.BufferDesc.Height = HEIGHT;
    Desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Desc.SampleDesc.Count = 1;
    Desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    Desc.BufferCount = Effects[Index].Buffers;
    Desc.OutputWindow = hWnd;
    Desc.Windowed = TRUE;
    Desc.SwapEffect = Effects[Index].Effect;
    hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                       &Desc, &SwapChain, &Device, NULL, &Context);
    ok(hr == S_OK, "%s: D3D11CreateDeviceAndSwapChain returned 0x%lx\n", Name, hr);
    if (FAILED(hr))
        goto Quit;

    hr = IDXGISwapChain_GetBuffer(SwapChain, 0, &IID_ID3D11Texture2D, (void **)&BackBuffer);
    ok(hr == S_OK, "%s: GetBuffer returned 0x%lx\n", Name, hr);
    if (FAILED(hr))
        goto Quit;
    hr = ID3D11Device_CreateRenderTargetView(Device, (ID3D11Resource *)BackBuffer, NULL, &View);
    ok(hr == S_OK, "%s: CreateRenderTargetView returned 0x%lx\n", Name, hr);
    if (FAILED(hr))
        goto Quit;

    /* Render: the back buffer must hold what was drawn */
    ID3D11DeviceContext_ClearRenderTargetView(Context, View, Green);
    Texel = ReadTexel(Device, Context, BackBuffer, WIDTH / 2, HEIGHT / 2);
    ok((Texel & 0xffffff) == 0x00ff00, "%s: back buffer texel 0x%08lx, not green\n", Name, Texel);

    /* Present: the window must show it. Present twice, as flip models show the buffer after a flip. */
    for (i = 0; i < 2; i++)
    {
        if (i)
        {
            ID3D11DeviceContext_OMSetRenderTargets(Context, 1, &View, NULL);
            ID3D11DeviceContext_ClearRenderTargetView(Context, View, Green);
        }
        hr = IDXGISwapChain_Present(SwapChain, 0, 0);
        ok(hr == S_OK, "%s: Present %u returned 0x%lx\n", Name, i, hr);
        PumpMessages();
    }
    /* Present queues the frame, as on Windows: give it time to reach the screen */
    Start = GetTickCount();
    do
    {
        PumpMessages();
        hDC = GetDC(NULL);
        Pixel = GetPixel(hDC, WIDTH / 2, HEIGHT / 2);
        ReleaseDC(NULL, hDC);
        if (Pixel == RGB(0, 255, 0))
            break;
        Sleep(100);
    } while (GetTickCount() - Start < 30000);
    ok(Pixel == RGB(0, 255, 0), "%s: screen pixel 0x%06lx after Present, not green\n", Name, Pixel);
    trace("%s: on the screen after %lu ms\n", Name, GetTickCount() - Start);

Quit:
    if (View) ID3D11RenderTargetView_Release(View);
    if (BackBuffer) ID3D11Texture2D_Release(BackBuffer);
    if (Context) ID3D11DeviceContext_Release(Context);
    if (SwapChain)
    {
        hr = IDXGISwapChain_SetFullscreenState(SwapChain, FALSE, NULL);
        IDXGISwapChain_Release(SwapChain);
    }
    if (Device) ID3D11Device_Release(Device);
    DestroyWindow(hWnd);
}

START_TEST(present)
{
    UINT i;

    for (i = 0; i < ARRAYSIZE(Effects); i++)
        TestPresent(i);
}
