/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Multisampling of a Direct3D 11 device
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Feature level 10_1 requires 4x multisampling of RGBA8 and BGRA8 render
 * targets, and every Windows driver (WARP too) has it. ANGLE asks for no
 * sample count of a format without D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET,
 * and Chromium then finds no format to draw to.
 */

#define COBJMACROS
#include <apitest.h>
#include <d3d11.h>

static void
TestFormat(ID3D11Device *Device, DXGI_FORMAT Format, BOOL RenderTarget, const char *Name)
{
    const UINT Required = D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                          (RenderTarget ? D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE |
                                          D3D11_FORMAT_SUPPORT_MULTISAMPLE_LOAD : 0);
    UINT Support = 0, Levels = 0;
    HRESULT hr;

    hr = ID3D11Device_CheckFormatSupport(Device, Format, &Support);
    ok(hr == S_OK, "%s: CheckFormatSupport returned 0x%lx\n", Name, hr);
    ok((Support & Required) == Required, "%s: support 0x%x lacks 0x%x\n", Name, Support, Required & ~Support);

    hr = ID3D11Device_CheckMultisampleQualityLevels(Device, Format, 4, &Levels);
    ok(hr == S_OK, "%s: CheckMultisampleQualityLevels(4) returned 0x%lx\n", Name, hr);
    ok(Levels >= 1, "%s: %u quality levels at 4x\n", Name, Levels);

    Levels = 0;
    hr = ID3D11Device_CheckMultisampleQualityLevels(Device, Format, 1, &Levels);
    ok(hr == S_OK && Levels == 1, "%s: 1x: hr 0x%lx, %u levels\n", Name, hr, Levels);
}

/* Clear a 4x render target, resolve it, read the resolved texel back. */
static void
TestResolve(ID3D11Device *Device, ID3D11DeviceContext *Context)
{
    static const float Green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    D3D11_TEXTURE2D_DESC Desc = { 0 };
    ID3D11Texture2D *Multi = NULL, *Single = NULL, *Staging = NULL, *Depth = NULL;
    ID3D11RenderTargetView *View = NULL;
    D3D11_MAPPED_SUBRESOURCE Map;
    HRESULT hr;

    Desc.Width = Desc.Height = 16;
    Desc.MipLevels = Desc.ArraySize = 1;
    Desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    Desc.SampleDesc.Count = 4;
    Desc.Usage = D3D11_USAGE_DEFAULT;
    Desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(Device, &Desc, NULL, &Multi);
    ok(hr == S_OK, "CreateTexture2D(4x) returned 0x%lx\n", hr);

    Desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    Desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    hr = ID3D11Device_CreateTexture2D(Device, &Desc, NULL, &Depth);
    ok(hr == S_OK, "CreateTexture2D(4x depth) returned 0x%lx\n", hr);

    Desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    Desc.SampleDesc.Count = 1;
    Desc.BindFlags = 0;
    hr = ID3D11Device_CreateTexture2D(Device, &Desc, NULL, &Single);
    ok(hr == S_OK, "CreateTexture2D returned 0x%lx\n", hr);
    Desc.Usage = D3D11_USAGE_STAGING;
    Desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = ID3D11Device_CreateTexture2D(Device, &Desc, NULL, &Staging);
    ok(hr == S_OK, "CreateTexture2D(staging) returned 0x%lx\n", hr);
    if (!Multi || !Single || !Staging)
        goto Quit;

    hr = ID3D11Device_CreateRenderTargetView(Device, (ID3D11Resource *)Multi, NULL, &View);
    ok(hr == S_OK, "CreateRenderTargetView returned 0x%lx\n", hr);
    if (!View)
        goto Quit;
    ID3D11DeviceContext_ClearRenderTargetView(Context, View, Green);
    ID3D11DeviceContext_ResolveSubresource(Context, (ID3D11Resource *)Single, 0,
                                           (ID3D11Resource *)Multi, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    ID3D11DeviceContext_CopyResource(Context, (ID3D11Resource *)Staging, (ID3D11Resource *)Single);
    hr = ID3D11DeviceContext_Map(Context, (ID3D11Resource *)Staging, 0, D3D11_MAP_READ, 0, &Map);
    ok(hr == S_OK, "Map returned 0x%lx\n", hr);
    if (hr == S_OK)
    {
        DWORD Texel = ((DWORD *)((BYTE *)Map.pData + 8 * Map.RowPitch))[8];

        ok(Texel == 0xff00ff00, "resolved texel 0x%08lx, not green\n", Texel);
        ID3D11DeviceContext_Unmap(Context, (ID3D11Resource *)Staging, 0);
    }

Quit:
    if (View)
        ID3D11RenderTargetView_Release(View);
    if (Staging)
        ID3D11Texture2D_Release(Staging);
    if (Single)
        ID3D11Texture2D_Release(Single);
    if (Depth)
        ID3D11Texture2D_Release(Depth);
    if (Multi)
        ID3D11Texture2D_Release(Multi);
}

static void
TestDriver(D3D_DRIVER_TYPE DriverType, const char *Name)
{
    ID3D11Device *Device;
    ID3D11DeviceContext *Context;
    D3D_FEATURE_LEVEL Level;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, DriverType, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                           &Device, &Level, &Context);
    ok(hr == S_OK, "%s: D3D11CreateDevice returned 0x%lx\n", Name, hr);
    if (FAILED(hr))
        return;

    trace("%s: feature level 0x%x\n", Name, Level);
    if (Level >= D3D_FEATURE_LEVEL_10_1)
    {
        TestFormat(Device, DXGI_FORMAT_R8G8B8A8_UNORM, TRUE, "R8G8B8A8_UNORM");
        TestFormat(Device, DXGI_FORMAT_B8G8R8A8_UNORM, TRUE, "B8G8R8A8_UNORM");
        TestFormat(Device, DXGI_FORMAT_D24_UNORM_S8_UINT, FALSE, "D24_UNORM_S8_UINT");
        TestResolve(Device, Context);
    }
    else
    {
        skip("%s: feature level 0x%x below 10_1\n", Name, Level);
    }

    ID3D11DeviceContext_Release(Context);
    ID3D11Device_Release(Device);
}

START_TEST(multisample)
{
    TestDriver(D3D_DRIVER_TYPE_HARDWARE, "hardware");
    TestDriver(D3D_DRIVER_TYPE_WARP, "WARP");
}
