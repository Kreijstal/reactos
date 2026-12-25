/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Direct3D 11 resources when the memory runs out
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define COBJMACROS
#include <apitest.h>
#include <d3d11.h>

#define TEXTURE_SIZE 2048
#define MAX_TEXTURES 256

START_TEST(nomemory)
{
    static ID3D11Texture2D *textures[MAX_TEXTURES];
    D3D11_TEXTURE2D_DESC desc = {TEXTURE_SIZE, TEXTURE_SIZE, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0},
            D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Device *device;
    volatile DWORD value;
    HRESULT hr;
    UINT i, count;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context);
    if (FAILED(hr))
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context);
    if (FAILED(hr))
    {
        skip("No Direct3D 11 device, hr 0x%08lx\n", hr);
        return;
    }

    /* Where the memory ends differs. Until then everything works, and then
     * there is an error: never a success without memory. */
    for (count = 0; count < MAX_TEXTURES; ++count)
    {
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &textures[count]);
        if (FAILED(hr))
            break;

        map.pData = NULL;
        hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)textures[count], 0, D3D11_MAP_READ, 0, &map);
        if (SUCCEEDED(hr))
        {
            ok(map.pData != NULL, "Texture %u is mapped nowhere\n", count);
            ok(map.RowPitch >= TEXTURE_SIZE * 4, "Texture %u: row pitch %u\n", count, map.RowPitch);
            if (map.pData)
                value = *(DWORD *)((BYTE *)map.pData + (TEXTURE_SIZE - 1) * map.RowPitch);
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)textures[count], 0);
        }
        if (FAILED(hr) || !map.pData)
        {
            ++count;
            break;
        }
    }
    trace("%u textures, hr 0x%08lx\n", count, hr);
    ok(count > 1, "Not even one texture\n");
    if (FAILED(hr))
        ok(hr == E_OUTOFMEMORY || hr == DXGI_ERROR_DEVICE_REMOVED, "hr 0x%08lx\n", hr);

    for (i = 0; i < count; ++i)
    {
        if (textures[i])
            ID3D11Texture2D_Release(textures[i]);
    }
    (void)value;
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
}
