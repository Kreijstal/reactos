/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Pixels of Direct2D sprite batches and of the mask invert mode
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define COBJMACROS
#include <apitest.h>
#include <initguid.h>
#include <d3d11.h>
#include <d2d1_3.h>

#define SIZE 16

static ID3D11Device *d3d_device;
static ID3D11DeviceContext *d3d_context;
static ID2D1DeviceContext3 *context;
static ID3D11Texture2D *target_texture, *staging;

static ID2D1Bitmap1 *create_bitmap(UINT width, UINT height, const DWORD *pixels)
{
    D2D1_BITMAP_PROPERTIES1 properties = {{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96.0f, 96.0f};
    D2D1_SIZE_U size = {width, height};
    ID2D1Bitmap1 *bitmap = NULL;
    HRESULT hr;

    hr = ID2D1DeviceContext_CreateBitmap((ID2D1DeviceContext *)context, size, pixels, width * sizeof(*pixels),
                                         &properties, &bitmap);
    ok(hr == S_OK, "CreateBitmap failed, hr 0x%08lx\n", hr);
    return bitmap;
}

static BOOL near_pixel(DWORD a, DWORD b)
{
    int i;

    for (i = 0; i < 32; i += 8)
    {
        if (abs((int)((a >> i) & 0xff) - (int)((b >> i) & 0xff)) > 2)
            return FALSE;
    }
    return TRUE;
}

static void check_pixel_(int line, UINT x, UINT y, DWORD expected)
{
    D3D11_MAPPED_SUBRESOURCE map;
    DWORD pixel;
    HRESULT hr;

    ID3D11DeviceContext_CopyResource(d3d_context, (ID3D11Resource *)staging, (ID3D11Resource *)target_texture);
    hr = ID3D11DeviceContext_Map(d3d_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
    ok_(__FILE__, line)(hr == S_OK, "Map failed, hr 0x%08lx\n", hr);
    if (FAILED(hr))
        return;
    pixel = ((const DWORD *)((const BYTE *)map.pData + y * map.RowPitch))[x];
    ID3D11DeviceContext_Unmap(d3d_context, (ID3D11Resource *)staging, 0);
    ok_(__FILE__, line)(near_pixel(pixel, expected), "Pixel %u,%u is 0x%08lx, expected 0x%08lx\n",
                        x, y, pixel, expected);
}
#define check_pixel(x, y, expected) check_pixel_(__LINE__, x, y, expected)

static void begin(float r, float g, float b, float a)
{
    D2D1_COLOR_F color = {r, g, b, a};

    ID2D1DeviceContext3_BeginDraw(context);
    ID2D1DeviceContext3_Clear(context, &color);
}

static void end_(int line, HRESULT expected)
{
    HRESULT hr = ID2D1DeviceContext3_EndDraw(context, NULL, NULL);

    ok_(__FILE__, line)(hr == expected, "EndDraw returned 0x%08lx, expected 0x%08lx\n", hr, expected);
}
#define end(expected) end_(__LINE__, expected)

static void test_sprites(void)
{
    static const DWORD pixels[] =
    {
        0xffffffff, 0xffff0000,
        0x80808080, 0x00000000,
    };
    static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    static const D2D1_MATRIX_3X2_F shift = {{{1.0f, 0.0f, 0.0f, 1.0f, 8.0f, 0.0f}}};
    static const D2D1_MATRIX_3X2_F down = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 8.0f}}};
    static const D2D1_RECT_F dests[] = {{0.0f, 0.0f, 4.0f, 4.0f}, {4.0f, 0.0f, 8.0f, 4.0f}, {0.0f, 4.0f, 4.0f, 8.0f}};
    static const D2D1_RECT_U sources[] = {{0, 0, 1, 1}, {1, 0, 2, 1}, {0, 1, 1, 2}};
    static const D2D1_COLOR_F colors[] = {{0.0f, 1.0f, 0.0f, 1.0f}, {0.5f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
    static const D2D1_COLOR_F half_red = {1.0f, 0.0f, 0.0f, 0.5f};
    ID2D1SpriteBatch *batch = NULL;
    ID2D1Bitmap1 *bitmap;
    HRESULT hr;

    hr = ID2D1DeviceContext3_CreateSpriteBatch(context, &batch);
    ok(hr == S_OK, "CreateSpriteBatch failed, hr 0x%08lx\n", hr);
    if (!batch)
        return;
    bitmap = create_bitmap(2, 2, pixels);

    hr = ID2D1SpriteBatch_AddSprites(batch, 3, dests, sources, colors, NULL, sizeof(*dests), sizeof(*sources),
                                     sizeof(*colors), 0);
    ok(hr == S_OK, "AddSprites failed, hr 0x%08lx\n", hr);
    hr = ID2D1SpriteBatch_AddSprites(batch, 1, dests, sources, &half_red, &shift, 0, 0, 0, 0);
    ok(hr == S_OK, "AddSprites failed, hr 0x%08lx\n", hr);

    /* Sprites have no antialiased edges. */
    ID2D1DeviceContext3_SetAntialiasMode(context, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    begin(0.0f, 0.0f, 0.0f, 1.0f);
    ID2D1DeviceContext3_DrawSpriteBatch(context, batch, 0, 1, (ID2D1Bitmap *)bitmap,
                                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_SPRITE_OPTIONS_NONE);
    end(D2DERR_WRONG_STATE);

    ID2D1DeviceContext3_SetAntialiasMode(context, D2D1_ANTIALIAS_MODE_ALIASED);
    begin(0.0f, 0.0f, 0.0f, 1.0f);
    ID2D1DeviceContext3_DrawSpriteBatch(context, batch, 2, 3, (ID2D1Bitmap *)bitmap,
                                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_SPRITE_OPTIONS_NONE);
    end(E_INVALIDARG);

    begin(0.0f, 0.0f, 0.0f, 1.0f);
    ID2D1DeviceContext3_DrawSpriteBatch(context, batch, 0, 4, (ID2D1Bitmap *)bitmap,
                                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_SPRITE_OPTIONS_NONE);
    end(S_OK);
    check_pixel(1, 1, 0xff00ff00);
    check_pixel(5, 1, 0xff800000);
    check_pixel(1, 5, 0xff000080);
    check_pixel(5, 5, 0xff000000);
    check_pixel(9, 1, 0xff800000);

    /* The transform of the target applies after that of the sprite, and stays. */
    ID2D1DeviceContext3_SetTransform(context, &down);
    begin(0.0f, 0.0f, 0.0f, 1.0f);
    ID2D1DeviceContext3_DrawSpriteBatch(context, batch, 3, 1, (ID2D1Bitmap *)bitmap,
                                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_SPRITE_OPTIONS_NONE);
    ID2D1DeviceContext3_DrawSpriteBatch(context, batch, 0, 1, (ID2D1Bitmap *)bitmap,
                                        D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_SPRITE_OPTIONS_NONE);
    end(S_OK);
    ID2D1DeviceContext3_SetTransform(context, &identity);
    check_pixel(9, 1, 0xff000000);
    check_pixel(9, 9, 0xff800000);
    check_pixel(1, 9, 0xff00ff00);

    ID2D1Bitmap1_Release(bitmap);
    ID2D1SpriteBatch_Release(batch);
}

static void test_mask_invert(void)
{
    static const DWORD pixels[] = {0xffffffff, 0x00000000};
    static const D2D1_POINT_2F offset = {4.0f, 0.0f};
    ID2D1Bitmap1 *bitmap = create_bitmap(2, 1, pixels);

    begin(1.0f, 0.0f, 0.2f, 1.0f);
    ID2D1DeviceContext3_DrawImage(context, (ID2D1Image *)bitmap, &offset, NULL,
                                  D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_MASK_INVERT);
    /* The mode is for one image only. */
    ID2D1DeviceContext3_DrawImage(context, (ID2D1Image *)bitmap, NULL, NULL,
                                  D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    end(S_OK);
    check_pixel(4, 0, 0xff00ffcc);
    check_pixel(5, 0, 0xffff0033);
    check_pixel(0, 0, 0xffffffff);
    check_pixel(1, 0, 0xffff0033);
    ID2D1Bitmap1_Release(bitmap);
}

START_TEST(sprites)
{
    D3D_DRIVER_TYPE types[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    D2D1_BITMAP_PROPERTIES1 properties = {{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96.0f, 96.0f,
                                          D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW};
    D3D11_TEXTURE2D_DESC desc = {0};
    ID2D1DeviceContext *context0 = NULL;
    ID2D1Device *d2d_device = NULL;
    IDXGIDevice *dxgi_device;
    ID2D1Factory1 *factory;
    IDXGISurface *surface;
    ID2D1Bitmap1 *target;
    HRESULT hr = E_FAIL;
    UINT i;

    if (GetNTVersion() < _WIN32_WINNT_WIN10)
    {
        skip("ID2D1DeviceContext3 needs Windows 10\n");
        return;
    }

    for (i = 0; i < ARRAYSIZE(types) && FAILED(hr); ++i)
        hr = D3D11CreateDevice(NULL, types[i], NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                               D3D11_SDK_VERSION, &d3d_device, NULL, &d3d_context);
    if (FAILED(hr))
    {
        skip("No Direct3D 11 device, hr 0x%08lx\n", hr);
        return;
    }

    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory1, NULL, (void **)&factory);
    ok(hr == S_OK, "D2D1CreateFactory failed, hr 0x%08lx\n", hr);
    ID3D11Device_QueryInterface(d3d_device, &IID_IDXGIDevice, (void **)&dxgi_device);
    hr = ID2D1Factory1_CreateDevice(factory, dxgi_device, &d2d_device);
    ok(hr == S_OK, "CreateDevice failed, hr 0x%08lx\n", hr);
    hr = ID2D1Device_CreateDeviceContext(d2d_device, D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context0);
    ok(hr == S_OK, "CreateDeviceContext failed, hr 0x%08lx\n", hr);
    hr = ID2D1DeviceContext_QueryInterface(context0, &IID_ID2D1DeviceContext3, (void **)&context);
    ok(hr == S_OK, "No ID2D1DeviceContext3, hr 0x%08lx\n", hr);

    desc.Width = SIZE;
    desc.Height = SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(d3d_device, &desc, NULL, &target_texture);
    ok(hr == S_OK, "CreateTexture2D failed, hr 0x%08lx\n", hr);
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(d3d_device, &desc, NULL, &staging);
    ok(hr == S_OK, "CreateTexture2D failed, hr 0x%08lx\n", hr);
    ID3D11Texture2D_QueryInterface(target_texture, &IID_IDXGISurface, (void **)&surface);
    hr = ID2D1DeviceContext3_CreateBitmapFromDxgiSurface(context, surface, &properties, &target);
    ok(hr == S_OK, "CreateBitmapFromDxgiSurface failed, hr 0x%08lx\n", hr);
    ID2D1DeviceContext3_SetTarget(context, (ID2D1Image *)target);
    ID2D1DeviceContext3_SetAntialiasMode(context, D2D1_ANTIALIAS_MODE_ALIASED);

    test_mask_invert();
    test_sprites();

    ID2D1Bitmap1_Release(target);
    IDXGISurface_Release(surface);
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(target_texture);
    ID2D1DeviceContext3_Release(context);
    ID2D1DeviceContext_Release(context0);
    ID2D1Device_Release(d2d_device);
    ID2D1Factory1_Release(factory);
    IDXGIDevice_Release(dxgi_device);
    ID3D11DeviceContext_Release(d3d_context);
    ID3D11Device_Release(d3d_device);
}
