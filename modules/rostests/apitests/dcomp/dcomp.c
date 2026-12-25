/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for DirectComposition surfaces, visuals and targets
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * The results are read from the screen, because composed visuals are not part
 * of the window's GDI surface with DWM.
 */

#define COBJMACROS
#include <apitest.h>
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dcomp.h>

HRESULT WINAPI DCompositionCreateDevice2(IUnknown *rendering_device, REFIID iid, void **device);
HRESULT WINAPI DCompositionCreateSurfaceHandle(DWORD access, SECURITY_ATTRIBUTES *attributes, HANDLE *handle);

#define WINDOW_X 120
#define WINDOW_Y 90
#define SIZE 100

#define RED     RGB(255, 0, 0)
#define GREEN   RGB(0, 255, 0)
#define BLUE    RGB(0, 0, 255)
#define WHITE   RGB(255, 255, 255)

static ID3D11Device *d3d_device;
static ID3D11DeviceContext *d3d_context;
static IDXGIDevice *dxgi_device;
static IDXGIFactoryMedia *factory_media;
static IDCompositionDesktopDevice *device;

static void pump_messages(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    MSG msg;

    do
    {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
        Sleep(5);
    } while ((LONG)(end - GetTickCount()) > 0);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    PAINTSTRUCT ps;

    if (msg == WM_PAINT)
    {
        /* Draws nothing but the background brush */
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static HWND create_window(int x, int y, int width, int height, const WCHAR *class_name)
{
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, class_name, L"dcomp test", WS_POPUP | WS_VISIBLE,
                                x, y, width, height, NULL, NULL, GetModuleHandleW(NULL), NULL);

    ok(hwnd != NULL, "CreateWindowExW failed, error %lu\n", GetLastError());
    UpdateWindow(hwnd);
    pump_messages(50);
    return hwnd;
}

static BOOL near_color(COLORREF a, COLORREF b)
{
    return abs(GetRValue(a) - GetRValue(b)) <= 3 && abs(GetGValue(a) - GetGValue(b)) <= 3
           && abs(GetBValue(a) - GetBValue(b)) <= 3;
}

/* Wait until the pixel of the screen under the client position has the color. */
static void check_pixel_(int line, HWND hwnd, int x, int y, COLORREF expected)
{
    DWORD end = GetTickCount() + 2000;
    POINT pt = {x, y};
    COLORREF color;
    HDC dc;

    ClientToScreen(hwnd, &pt);
    do
    {
        pump_messages(20);
        dc = GetDC(NULL);
        color = GetPixel(dc, pt.x, pt.y);
        ReleaseDC(NULL, dc);
    } while (!near_color(color, expected) && (LONG)(end - GetTickCount()) > 0);
    ok_(__FILE__, line)(near_color(color, expected), "Pixel %d,%d is 0x%06lx, expected 0x%06lx\n",
                        x, y, color, expected);
}
#define check_pixel(hwnd, x, y, expected) check_pixel_(__LINE__, hwnd, x, y, expected)

static void commit_(int line)
{
    HRESULT hr = IDCompositionDesktopDevice_Commit(device);

    ok_(__FILE__, line)(hr == S_OK, "Commit failed, hr 0x%08lx\n", hr);
    hr = IDCompositionDesktopDevice_WaitForCommitCompletion(device);
    ok_(__FILE__, line)(hr == S_OK, "WaitForCommitCompletion failed, hr 0x%08lx\n", hr);
}
#define commit() commit_(__LINE__)

static void fill_texture(ID3D11Texture2D *texture, const RECT *rect, DWORD bgra)
{
    UINT width = rect->right - rect->left, height = rect->bottom - rect->top, i;
    DWORD *pixels = malloc(width * height * sizeof(*pixels));
    D3D11_BOX box = {rect->left, rect->top, 0, rect->right, rect->bottom, 1};

    for (i = 0; i < width * height; ++i)
        pixels[i] = bgra;
    ID3D11DeviceContext_UpdateSubresource(d3d_context, (ID3D11Resource *)texture, 0, &box,
                                          pixels, width * sizeof(*pixels), 0);
    free(pixels);
}

static void draw_surface_(int line, IDCompositionSurface *surface, const RECT *rect, DWORD bgra)
{
    ID3D11Texture2D *texture;
    POINT offset;
    RECT update;
    HRESULT hr;

    hr = IDCompositionSurface_BeginDraw(surface, rect, &IID_ID3D11Texture2D, (void **)&texture, &offset);
    ok_(__FILE__, line)(hr == S_OK, "BeginDraw failed, hr 0x%08lx\n", hr);
    if (FAILED(hr))
        return;
    /* The offset is the position of the update rectangle in the texture. */
    SetRect(&update, offset.x, offset.y, offset.x + rect->right - rect->left, offset.y + rect->bottom - rect->top);
    fill_texture(texture, &update, bgra);
    ID3D11Texture2D_Release(texture);
    hr = IDCompositionSurface_EndDraw(surface);
    ok_(__FILE__, line)(hr == S_OK, "EndDraw failed, hr 0x%08lx\n", hr);
}
#define draw_surface(surface, rect, bgra) draw_surface_(__LINE__, surface, rect, bgra)

static IDCompositionVisual2 *create_visual(void)
{
    IDCompositionVisual2 *visual = NULL;
    HRESULT hr = IDCompositionDesktopDevice_CreateVisual(device, &visual);

    ok(hr == S_OK, "CreateVisual failed, hr 0x%08lx\n", hr);
    return visual;
}

static IDCompositionVisual2 *create_filled_visual(UINT width, UINT height, DWORD bgra)
{
    IDCompositionVisual2 *visual = create_visual();
    IDCompositionSurface *surface;
    RECT rect = {0, 0, width, height};
    HRESULT hr;

    hr = IDCompositionDesktopDevice_CreateSurface(device, width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                  DXGI_ALPHA_MODE_PREMULTIPLIED, &surface);
    ok(hr == S_OK, "CreateSurface failed, hr 0x%08lx\n", hr);
    draw_surface(surface, &rect, bgra);
    hr = IDCompositionVisual2_SetContent(visual, (IUnknown *)surface);
    ok(hr == S_OK, "SetContent failed, hr 0x%08lx\n", hr);
    IDCompositionSurface_Release(surface);
    return visual;
}

static HRESULT create_swapchain(HANDLE handle, UINT size, DXGI_ALPHA_MODE alpha_mode, IDXGISwapChain2 **swapchain)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    IDXGISwapChain1 *swapchain1 = NULL;
    HRESULT hr;

    *swapchain = NULL;
    desc.Width = size;
    desc.Height = size;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = alpha_mode;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    hr = IDXGIFactoryMedia_CreateSwapChainForCompositionSurfaceHandle(factory_media, (IUnknown *)d3d_device,
                                                                      handle, &desc, NULL, &swapchain1);
    if (SUCCEEDED(hr))
    {
        hr = IDXGISwapChain1_QueryInterface(swapchain1, &IID_IDXGISwapChain2, (void **)swapchain);
        ok(hr == S_OK, "No IDXGISwapChain2, hr 0x%08lx\n", hr);
        IDXGISwapChain1_Release(swapchain1);
    }
    return hr;
}

static void present_color_(int line, IDXGISwapChain2 *swapchain, UINT size, DWORD bgra)
{
    ID3D11Texture2D *texture;
    RECT rect = {0, 0, size, size};
    HRESULT hr;

    hr = IDXGISwapChain2_GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void **)&texture);
    ok_(__FILE__, line)(hr == S_OK, "GetBuffer failed, hr 0x%08lx\n", hr);
    fill_texture(texture, &rect, bgra);
    ID3D11Texture2D_Release(texture);
    hr = IDXGISwapChain2_Present(swapchain, 0, 0);
    ok_(__FILE__, line)(hr == S_OK, "Present failed, hr 0x%08lx\n", hr);
}
#define present_color(swapchain, size, bgra) present_color_(__LINE__, swapchain, size, bgra)

static IDCompositionTarget *create_target(HWND hwnd, IDCompositionVisual2 *root)
{
    IDCompositionTarget *target = NULL;
    HRESULT hr;

    hr = IDCompositionDesktopDevice_CreateTargetForHwnd(device, hwnd, TRUE, &target);
    ok(hr == S_OK, "CreateTargetForHwnd failed, hr 0x%08lx\n", hr);
    hr = IDCompositionTarget_SetRoot(target, (IDCompositionVisual *)root);
    ok(hr == S_OK, "SetRoot failed, hr 0x%08lx\n", hr);
    return target;
}

static void test_surface(void)
{
    static const RECT full = {0, 0, SIZE, SIZE}, part = {50, 50, SIZE, SIZE}, outside = {0, 0, SIZE + 1, SIZE};
    IDCompositionSurface *surface;
    IDCompositionVisual2 *visual;
    IDCompositionTarget *target, *target2;
    IDXGISurface *object;
    POINT offset;
    HRESULT hr;
    HWND hwnd;

    hwnd = create_window(WINDOW_X, WINDOW_Y, SIZE, SIZE, L"dcomp_test_white");
    check_pixel(hwnd, 25, 25, WHITE);

    hr = IDCompositionDesktopDevice_CreateSurface(device, SIZE, SIZE, DXGI_FORMAT_B8G8R8A8_UNORM,
                                                  DXGI_ALPHA_MODE_PREMULTIPLIED, &surface);
    ok(hr == S_OK, "CreateSurface failed, hr 0x%08lx\n", hr);

    hr = IDCompositionSurface_EndDraw(surface);
    ok(hr == DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED, "Unexpected hr 0x%08lx\n", hr);
    hr = IDCompositionSurface_BeginDraw(surface, &outside, &IID_IDXGISurface, (void **)&object, &offset);
    ok(hr == E_INVALIDARG, "Unexpected hr 0x%08lx\n", hr);
    draw_surface(surface, &full, 0xffff0000);

    visual = create_visual();
    hr = IDCompositionVisual2_SetContent(visual, (IUnknown *)surface);
    ok(hr == S_OK, "SetContent failed, hr 0x%08lx\n", hr);
    target = create_target(hwnd, visual);
    hr = IDCompositionDesktopDevice_CreateTargetForHwnd(device, hwnd, TRUE, &target2);
    ok(hr == DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED, "Unexpected hr 0x%08lx\n", hr);

    /* Nothing shows before the commit. */
    pump_messages(100);
    check_pixel(hwnd, 25, 25, WHITE);
    commit();
    check_pixel(hwnd, 25, 25, RED);
    check_pixel(hwnd, 75, 75, RED);

    /* The same holds for a new content of the surface. */
    draw_surface(surface, &part, 0xff0000ff);
    pump_messages(100);
    check_pixel(hwnd, 75, 75, RED);
    commit();
    check_pixel(hwnd, 75, 75, BLUE);
    check_pixel(hwnd, 25, 25, RED);

    /* The window reappears without the target. */
    IDCompositionTarget_Release(target);
    commit();
    check_pixel(hwnd, 25, 25, WHITE);

    IDCompositionVisual2_Release(visual);
    IDCompositionSurface_Release(surface);
    DestroyWindow(hwnd);
}

static void test_visuals(void)
{
    static const D2D_RECT_F clip = {0.0f, 0.0f, 20.0f, 20.0f};
    IDCompositionVisual2 *root, *red, *green, *blue;
    IDCompositionEffectGroup *effect;
    IDCompositionTarget *target;
    D2D_MATRIX_3X2_F matrix;
    HRESULT hr;
    HWND hwnd;

    memset(&matrix, 0, sizeof(matrix));

    hwnd = create_window(WINDOW_X, WINDOW_Y, SIZE, SIZE, L"dcomp_test_white");
    root = create_visual();
    red = create_filled_visual(40, 40, 0xffff0000);
    green = create_filled_visual(40, 40, 0xff00ff00);
    blue = create_filled_visual(40, 40, 0xff0000ff);
    target = create_target(hwnd, root);

    /* Without a reference, "above no sibling" is the bottom, and "below no sibling" the top. */
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)green, FALSE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)red, TRUE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    commit();
    check_pixel(hwnd, 10, 10, GREEN);
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)blue, FALSE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    commit();
    check_pixel(hwnd, 10, 10, BLUE);
    check_pixel(hwnd, 60, 60, WHITE);

    /* With one, it is relative to the sibling. */
    hr = IDCompositionVisual2_RemoveVisual(root, (IDCompositionVisual *)blue);
    ok(hr == S_OK, "RemoveVisual failed, hr 0x%08lx\n", hr);
    hr = IDCompositionVisual2_RemoveVisual(root, (IDCompositionVisual *)blue);
    ok(hr == E_INVALIDARG, "Unexpected hr 0x%08lx\n", hr);
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)blue, FALSE, (IDCompositionVisual *)green);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    IDCompositionVisual2_SetOffsetX(blue, 20.0f);
    IDCompositionVisual2_SetOffsetX(red, 40.0f);
    commit();
    check_pixel(hwnd, 30, 10, GREEN);
    check_pixel(hwnd, 50, 10, BLUE);
    check_pixel(hwnd, 70, 10, RED);

    /* The offset applies before the transform. */
    IDCompositionVisual2_RemoveAllVisuals(root);
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)red, FALSE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    matrix._11 = 0.5f;
    matrix._22 = 0.5f;
    IDCompositionVisual2_SetTransform(red, &matrix);
    commit();
    check_pixel(hwnd, 22, 10, RED);
    check_pixel(hwnd, 38, 18, RED);
    check_pixel(hwnd, 18, 10, WHITE);
    check_pixel(hwnd, 42, 10, WHITE);
    check_pixel(hwnd, 30, 22, WHITE);

    /* The clip of a visual moves with it, and includes the children. */
    hr = IDCompositionVisual2_AddVisual(root, (IDCompositionVisual *)green, FALSE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    IDCompositionVisual2_SetOffsetX(green, 50.0f);
    IDCompositionVisual2_SetOffsetY(green, 50.0f);
    IDCompositionVisual2_SetOffsetX(blue, 10.0f);
    hr = IDCompositionVisual2_AddVisual(green, (IDCompositionVisual *)blue, FALSE, NULL);
    ok(hr == S_OK, "AddVisual failed, hr 0x%08lx\n", hr);
    IDCompositionVisual2_SetClip(green, &clip);
    commit();
    check_pixel(hwnd, 55, 60, GREEN);
    check_pixel(hwnd, 65, 60, BLUE);
    check_pixel(hwnd, 75, 60, WHITE);
    check_pixel(hwnd, 55, 75, WHITE);

    /* The opacity is that of the visual and its children together. */
    hr = IDCompositionDesktopDevice_CreateEffectGroup(device, &effect);
    ok(hr == S_OK, "CreateEffectGroup failed, hr 0x%08lx\n", hr);
    hr = IDCompositionEffectGroup_SetOpacity(effect, 0.5f);
    ok(hr == S_OK, "SetOpacity failed, hr 0x%08lx\n", hr);
    hr = IDCompositionVisual2_SetEffect(green, (IDCompositionEffect *)effect);
    ok(hr == S_OK, "SetEffect failed, hr 0x%08lx\n", hr);
    commit();
    check_pixel(hwnd, 55, 60, RGB(128, 255, 128));
    check_pixel(hwnd, 65, 60, RGB(128, 128, 255));
    /* Composing and painting again must not add up. */
    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
    commit();
    pump_messages(100);
    check_pixel(hwnd, 55, 60, RGB(128, 255, 128));

    IDCompositionEffectGroup_Release(effect);
    IDCompositionTarget_Release(target);
    IDCompositionVisual2_Release(blue);
    IDCompositionVisual2_Release(green);
    IDCompositionVisual2_Release(red);
    IDCompositionVisual2_Release(root);
    commit();
    DestroyWindow(hwnd);
}

static void test_surface_handle(void)
{
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), NULL, TRUE};
    IDXGISwapChain2 *swapchain, *swapchain2;
    HANDLE handle, duplicate;
    IUnknown *surface;
    DWORD flags;
    HRESULT hr;
    BOOL ret;

    hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, &attributes, &handle);
    ok(hr == S_OK, "DCompositionCreateSurfaceHandle failed, hr 0x%08lx\n", hr);
    ret = GetHandleInformation(handle, &flags);
    ok(ret && (flags & HANDLE_FLAG_INHERIT), "ret %d, flags 0x%lx\n", ret, flags);
    CloseHandle(handle);

    hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_READ, NULL, &handle);
    ok(hr == S_OK, "DCompositionCreateSurfaceHandle failed, hr 0x%08lx\n", hr);
    hr = create_swapchain(handle, SIZE, DXGI_ALPHA_MODE_IGNORE, &swapchain);
    ok(hr == E_ACCESSDENIED, "Unexpected hr 0x%08lx\n", hr);
    CloseHandle(handle);

    hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, NULL, &handle);
    ok(hr == S_OK, "DCompositionCreateSurfaceHandle failed, hr 0x%08lx\n", hr);
    hr = create_swapchain(handle, SIZE, DXGI_ALPHA_MODE_IGNORE, &swapchain);
    ok(hr == S_OK, "Creating the swapchain failed, hr 0x%08lx\n", hr);
    hr = create_swapchain(handle, SIZE, DXGI_ALPHA_MODE_IGNORE, &swapchain2);
    ok(FAILED(hr), "A surface got two swapchains\n");

    ret = DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS);
    ok(ret, "DuplicateHandle failed, error %lu\n", GetLastError());
    hr = IDCompositionDesktopDevice_CreateSurfaceFromHandle(device, duplicate, &surface);
    ok(hr == S_OK, "CreateSurfaceFromHandle failed, hr 0x%08lx\n", hr);
    IUnknown_Release(surface);
    CloseHandle(duplicate);

    IDXGISwapChain2_Release(swapchain);
    CloseHandle(handle);

    /* Another kind of object */
    handle = CreateEventW(NULL, FALSE, FALSE, NULL);
    hr = IDCompositionDesktopDevice_CreateSurfaceFromHandle(device, handle, &surface);
    ok(FAILED(hr), "An event is a surface\n");
    CloseHandle(handle);
}

static void test_swapchain(void)
{
    ID3D11Texture2D *texture;
    DXGI_MATRIX_3X2_F matrix = {0.5f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f};
    DXGI_PRESENT_PARAMETERS parameters = {0};
    RECT rect = {0, 0, SIZE, SIZE}, dirty = {20, 20, 40, 40};
    HANDLE handle, duplicate, latency;
    IDCompositionVisual2 *visual;
    IDCompositionTarget *target;
    IDXGISwapChain2 *swapchain;
    HWND hwnd, cover;
    IUnknown *surface;
    HRESULT hr;
    DWORD ret;

    hwnd = create_window(WINDOW_X, WINDOW_Y, SIZE, SIZE, L"dcomp_test_white");

    /* The consumer opens its duplicate of the handle first. */
    hr = DCompositionCreateSurfaceHandle(COMPOSITIONOBJECT_ALL_ACCESS, NULL, &handle);
    ok(hr == S_OK, "DCompositionCreateSurfaceHandle failed, hr 0x%08lx\n", hr);
    DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS);
    hr = IDCompositionDesktopDevice_CreateSurfaceFromHandle(device, duplicate, &surface);
    ok(hr == S_OK, "CreateSurfaceFromHandle failed, hr 0x%08lx\n", hr);
    CloseHandle(duplicate);
    visual = create_visual();
    hr = IDCompositionVisual2_SetContent(visual, surface);
    ok(hr == S_OK, "SetContent failed, hr 0x%08lx\n", hr);
    IUnknown_Release(surface);
    target = create_target(hwnd, visual);
    commit();

    hr = create_swapchain(handle, SIZE, DXGI_ALPHA_MODE_IGNORE, &swapchain);
    ok(hr == S_OK, "Creating the swapchain failed, hr 0x%08lx\n", hr);

    latency = IDXGISwapChain2_GetFrameLatencyWaitableObject(swapchain);
    ok(latency != NULL, "No waitable object\n");
    ret = WaitForSingleObject(latency, 1000);
    ok(ret == WAIT_OBJECT_0, "The first wait returned %lu\n", ret);
    ret = WaitForSingleObject(latency, 100);
    ok(ret == WAIT_TIMEOUT, "The second wait returned %lu\n", ret);

    /* No commit is needed to show the frames. The alpha is ignored. */
    present_color(swapchain, SIZE, 0x00ff0000);
    check_pixel(hwnd, 25, 25, RED);
    check_pixel(hwnd, 99, 99, RED);
    ret = WaitForSingleObject(latency, 1000);
    ok(ret == WAIT_OBJECT_0, "The wait after Present returned %lu\n", ret);
    CloseHandle(latency);
    present_color(swapchain, SIZE, 0xff00ff00);
    check_pixel(hwnd, 25, 25, GREEN);

    /* The content survives being covered. */
    cover = create_window(WINDOW_X - 10, WINDOW_Y - 10, 60, 60, L"dcomp_test_blue");
    check_pixel(hwnd, 25, 25, BLUE);
    DestroyWindow(cover);
    check_pixel(hwnd, 25, 25, GREEN);

    /* And a move of the window */
    SetWindowPos(hwnd, NULL, WINDOW_X + 130, WINDOW_Y + 40, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    check_pixel(hwnd, 25, 25, GREEN);
    present_color(swapchain, SIZE, 0xff0000ff);
    check_pixel(hwnd, 25, 25, BLUE);
    check_pixel(hwnd, 99, 99, BLUE);

    /* Dirty rectangles; the back buffer must be complete here. */
    IDXGISwapChain2_GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void **)&texture);
    fill_texture(texture, &rect, 0xff0000ff);
    fill_texture(texture, &dirty, 0xffff0000);
    hr = IDXGISwapChain2_ResizeBuffers(swapchain, 0, 50, 50, DXGI_FORMAT_UNKNOWN,
                                       DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    ok(hr == DXGI_ERROR_INVALID_CALL, "ResizeBuffers with a referenced buffer returned 0x%08lx\n", hr);
    ID3D11Texture2D_Release(texture);
    parameters.DirtyRectsCount = 1;
    parameters.pDirtyRects = &dirty;
    hr = IDXGISwapChain2_Present1(swapchain, 0, 0, &parameters);
    ok(hr == S_OK, "Present1 failed, hr 0x%08lx\n", hr);
    check_pixel(hwnd, 30, 30, RED);
    check_pixel(hwnd, 10, 10, BLUE);
    check_pixel(hwnd, 50, 50, BLUE);

    /* The matrix applies from the next frame on. */
    hr = IDXGISwapChain2_SetMatrixTransform(swapchain, &matrix);
    ok(hr == S_OK, "SetMatrixTransform failed, hr 0x%08lx\n", hr);
    present_color(swapchain, SIZE, 0xff00ff00);
    check_pixel(hwnd, 45, 45, GREEN);
    check_pixel(hwnd, 55, 55, WHITE);
    matrix._11 = matrix._22 = 1.0f;
    IDXGISwapChain2_SetMatrixTransform(swapchain, &matrix);

    ID3D11DeviceContext_ClearState(d3d_context);
    ID3D11DeviceContext_Flush(d3d_context);
    hr = IDXGISwapChain2_ResizeBuffers(swapchain, 0, 50, 50, DXGI_FORMAT_UNKNOWN,
                                       DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    ok(hr == S_OK, "ResizeBuffers failed, hr 0x%08lx\n", hr);
    present_color(swapchain, 50, 0xffff0000);
    check_pixel(hwnd, 45, 45, RED);
    check_pixel(hwnd, 55, 55, WHITE);

    IDCompositionTarget_Release(target);
    IDCompositionVisual2_Release(visual);
    IDXGISwapChain2_Release(swapchain);
    CloseHandle(handle);
    commit();
    DestroyWindow(hwnd);
}

static void test_swapchain_for_composition(void)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    IDCompositionVisual2 *visual;
    IDCompositionTarget *target;
    IDXGISwapChain1 *swapchain;
    IDXGISwapChain2 *swapchain2;
    IDXGIFactory2 *factory;
    HRESULT hr;
    HWND hwnd;

    hwnd = create_window(WINDOW_X, WINDOW_Y, SIZE, SIZE, L"dcomp_test_white");
    IDXGIFactoryMedia_QueryInterface(factory_media, &IID_IDXGIFactory2, (void **)&factory);

    desc.Width = SIZE;
    desc.Height = SIZE;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    hr = IDXGIFactory2_CreateSwapChainForComposition(factory, (IUnknown *)d3d_device, &desc, NULL, &swapchain);
    ok(hr == DXGI_ERROR_INVALID_CALL, "A blit model swapchain returned 0x%08lx\n", hr);
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    hr = IDXGIFactory2_CreateSwapChainForComposition(factory, (IUnknown *)d3d_device, &desc, NULL, &swapchain);
    ok(hr == S_OK, "CreateSwapChainForComposition failed, hr 0x%08lx\n", hr);
    IDXGIFactory2_Release(factory);
    IDXGISwapChain1_QueryInterface(swapchain, &IID_IDXGISwapChain2, (void **)&swapchain2);

    visual = create_visual();
    hr = IDCompositionVisual2_SetContent(visual, (IUnknown *)swapchain);
    ok(hr == S_OK, "SetContent failed, hr 0x%08lx\n", hr);
    target = create_target(hwnd, visual);
    commit();
    /* Premultiplied half transparent red over the white window */
    present_color(swapchain2, SIZE, 0x80800000);
    check_pixel(hwnd, 25, 25, RGB(255, 127, 127));
    present_color(swapchain2, SIZE, 0xff0000ff);
    check_pixel(hwnd, 25, 25, BLUE);

    /* The visual moves the frames with a commit only. */
    IDCompositionVisual2_SetOffsetX(visual, 50.0f);
    commit();
    check_pixel(hwnd, 25, 25, WHITE);
    check_pixel(hwnd, 75, 25, BLUE);

    IDCompositionTarget_Release(target);
    IDCompositionVisual2_Release(visual);
    IDXGISwapChain2_Release(swapchain2);
    IDXGISwapChain1_Release(swapchain);
    commit();
    DestroyWindow(hwnd);
}

START_TEST(dcomp)
{
    D3D_DRIVER_TYPE types[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    HRESULT hr = E_FAIL;
    IDXGIFactory1 *factory;
    WNDCLASSW wc = {0};
    UINT i;

    if (GetNTVersion() < _WIN32_WINNT_WINBLUE)
    {
        skip("IDCompositionDesktopDevice needs Windows 8.1\n");
        return;
    }

    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszClassName = L"dcomp_test_white";
    RegisterClassW(&wc);
    wc.hbrBackground = CreateSolidBrush(BLUE);
    wc.lpszClassName = L"dcomp_test_blue";
    RegisterClassW(&wc);

    for (i = 0; i < ARRAYSIZE(types) && FAILED(hr); ++i)
        hr = D3D11CreateDevice(NULL, types[i], NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                               D3D11_SDK_VERSION, &d3d_device, NULL, &d3d_context);
    if (FAILED(hr))
    {
        skip("No Direct3D 11 device, hr 0x%08lx\n", hr);
        return;
    }
    hr = ID3D11Device_QueryInterface(d3d_device, &IID_IDXGIDevice, (void **)&dxgi_device);
    ok(hr == S_OK, "No IDXGIDevice, hr 0x%08lx\n", hr);
    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    ok(hr == S_OK, "CreateDXGIFactory1 failed, hr 0x%08lx\n", hr);
    hr = IDXGIFactory1_QueryInterface(factory, &IID_IDXGIFactoryMedia, (void **)&factory_media);
    ok(hr == S_OK, "No IDXGIFactoryMedia, hr 0x%08lx\n", hr);
    IDXGIFactory1_Release(factory);
    hr = DCompositionCreateDevice2((IUnknown *)dxgi_device, &IID_IDCompositionDesktopDevice, (void **)&device);
    ok(hr == S_OK, "DCompositionCreateDevice2 failed, hr 0x%08lx\n", hr);
    if (!device || !factory_media)
        return;

    test_surface();
    test_visuals();
    test_surface_handle();
    test_swapchain();
    test_swapchain_for_composition();

    IDCompositionDesktopDevice_Release(device);
    IDXGIFactoryMedia_Release(factory_media);
    IDXGIDevice_Release(dxgi_device);
    ID3D11DeviceContext_Release(d3d_context);
    ID3D11Device_Release(d3d_device);
}
