/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Interfaces of Direct3D 11 device contexts
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#define COBJMACROS
#include <apitest.h>
#include <initguid.h>
#include <d3d11_4.h>

START_TEST(context)
{
    static const struct
    {
        const char *name;
        const GUID *iid;
        WORD version;
    } interfaces[] =
    {
        {"ID3D11DeviceContext1", &IID_ID3D11DeviceContext1, _WIN32_WINNT_WIN8},
        {"ID3D11DeviceContext2", &IID_ID3D11DeviceContext2, _WIN32_WINNT_WINBLUE},
        {"ID3D11DeviceContext3", &IID_ID3D11DeviceContext3, _WIN32_WINNT_WIN10},
        {"ID3D11DeviceContext4", &IID_ID3D11DeviceContext4, _WIN32_WINNT_WIN10},
    };
    ID3D11DeviceContext *context;
    ID3D11Device *device;
    IUnknown *object, *identity, *identity2;
    HRESULT hr;
    UINT i;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context);
    if (FAILED(hr))
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context);
    if (FAILED(hr))
    {
        skip("No Direct3D 11 device, hr 0x%08lx\n", hr);
        return;
    }
    ID3D11DeviceContext_QueryInterface(context, &IID_IUnknown, (void **)&identity);

    for (i = 0; i < ARRAYSIZE(interfaces); ++i)
    {
        object = NULL;
        hr = ID3D11DeviceContext_QueryInterface(context, interfaces[i].iid, (void **)&object);
        /* The platform updates bring newer interfaces to Windows 7. */
        if (GetNTVersion() >= interfaces[i].version)
            ok(hr == S_OK, "No %s, hr 0x%08lx\n", interfaces[i].name, hr);
        else
            ok(hr == S_OK || hr == E_NOINTERFACE, "%s: hr 0x%08lx\n", interfaces[i].name, hr);
        if (!object)
            continue;
        IUnknown_QueryInterface(object, &IID_IUnknown, (void **)&identity2);
        ok(identity2 == identity, "%s belongs to another object\n", interfaces[i].name);
        IUnknown_Release(identity2);
        IUnknown_Release(object);
    }

    IUnknown_Release(identity);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
}
