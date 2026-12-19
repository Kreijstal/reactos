/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     WARP, the Microsoft Basic Render Driver adapter
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Windows always has a software Direct3D adapter, the Microsoft Basic Render
 * Driver (PCI 1414:008C, DXGI_ADAPTER_FLAG_SOFTWARE). D3D_DRIVER_TYPE_WARP
 * and IDXGIFactory4::EnumWarpAdapter give it, and on a display without a
 * GPU it is the only adapter: D3D_DRIVER_TYPE_HARDWARE renders with it too.
 * ReactOS renders it with RosMesa's softpipe through wined3d, so the
 * GPU-less display of QEMU and Bochs is where the last part is tested.
 */

#define COBJMACROS
#include <apitest.h>
#include <initguid.h>
#include <d3d11.h>
#include <dxgi1_4.h>

#define BASIC_RENDER_VENDOR 0x1414
#define BASIC_RENDER_DEVICE 0x008c

static BOOL
IsBochsDisplay(void)
{
    DISPLAY_DEVICEW Device = { sizeof(Device) };

    return EnumDisplayDevicesW(NULL, 0, &Device, 0) && wcsstr(Device.DeviceID, L"VEN_1234&DEV_1111");
}

static void
CheckBasicRender(IDXGIAdapter *Adapter, const char *What)
{
    DXGI_ADAPTER_DESC1 Desc;
    IDXGIAdapter1 *Adapter1;
    HRESULT hr;

    hr = IDXGIAdapter_QueryInterface(Adapter, &IID_IDXGIAdapter1, (void **)&Adapter1);
    ok(hr == S_OK, "%s: QueryInterface(IDXGIAdapter1) returned 0x%lx\n", What, hr);
    if (FAILED(hr))
        return;
    hr = IDXGIAdapter1_GetDesc1(Adapter1, &Desc);
    ok(hr == S_OK, "%s: GetDesc1 returned 0x%lx\n", What, hr);
    if (SUCCEEDED(hr))
    {
        trace("%s: '%ls' %04x:%04x flags 0x%x\n", What, Desc.Description, Desc.VendorId, Desc.DeviceId, Desc.Flags);
        ok(Desc.VendorId == BASIC_RENDER_VENDOR && Desc.DeviceId == BASIC_RENDER_DEVICE,
           "%s: adapter %04x:%04x, not the Basic Render Driver\n", What, Desc.VendorId, Desc.DeviceId);
        ok(Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE, "%s: flags 0x%x, not software\n", What, Desc.Flags);
        ok(!wcscmp(Desc.Description, L"Microsoft Basic Render Driver"), "%s: '%ls'\n", What, Desc.Description);
    }
    IDXGIAdapter1_Release(Adapter1);
}

static void
CheckDevice(D3D_DRIVER_TYPE Type, const char *What, BOOL MustBeBasicRender)
{
    ID3D11Device *Device = NULL;
    IDXGIDevice *DxgiDevice;
    IDXGIAdapter *Adapter;
    D3D_FEATURE_LEVEL Level = 0;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, Type, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &Device, &Level, NULL);
    ok(hr == S_OK, "%s: D3D11CreateDevice returned 0x%lx\n", What, hr);
    if (FAILED(hr))
        return;
    trace("%s: feature level 0x%x\n", What, Level);
    /* WARP is Direct3D 10 and up; Direct3D 10 is what ANGLE needs */
    ok(Level >= (MustBeBasicRender ? D3D_FEATURE_LEVEL_10_0 : D3D_FEATURE_LEVEL_9_1),
       "%s: feature level 0x%x\n", What, Level);
    hr = ID3D11Device_QueryInterface(Device, &IID_IDXGIDevice, (void **)&DxgiDevice);
    ok(hr == S_OK, "%s: QueryInterface(IDXGIDevice) returned 0x%lx\n", What, hr);
    if (SUCCEEDED(hr))
    {
        hr = IDXGIDevice_GetAdapter(DxgiDevice, &Adapter);
        ok(hr == S_OK, "%s: GetAdapter returned 0x%lx\n", What, hr);
        if (SUCCEEDED(hr))
        {
            if (MustBeBasicRender)
                CheckBasicRender(Adapter, What);
            IDXGIAdapter_Release(Adapter);
        }
        IDXGIDevice_Release(DxgiDevice);
    }
    ID3D11Device_Release(Device);
}

START_TEST(warp)
{
    IDXGIFactory4 *Factory4;
    IDXGIFactory1 *Factory;
    IDXGIAdapter *Adapter;
    BOOL Bochs = IsBochsDisplay();
    HRESULT hr;

    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&Factory);
    ok(hr == S_OK, "CreateDXGIFactory1 returned 0x%lx\n", hr);
    if (FAILED(hr))
        return;

    /* WARP is always there */
    hr = IDXGIFactory1_QueryInterface(Factory, &IID_IDXGIFactory4, (void **)&Factory4);
    ok(hr == S_OK, "QueryInterface(IDXGIFactory4) returned 0x%lx\n", hr);
    if (SUCCEEDED(hr))
    {
        hr = IDXGIFactory4_EnumWarpAdapter(Factory4, &IID_IDXGIAdapter, (void **)&Adapter);
        ok(hr == S_OK, "EnumWarpAdapter returned 0x%lx\n", hr);
        if (SUCCEEDED(hr))
        {
            CheckBasicRender(Adapter, "EnumWarpAdapter");
            IDXGIAdapter_Release(Adapter);
        }
        IDXGIFactory4_Release(Factory4);
    }
    CheckDevice(D3D_DRIVER_TYPE_WARP, "WARP", TRUE);

    /* Without a GPU it is the first adapter, and the hardware one */
    if (Bochs)
    {
        hr = IDXGIFactory1_EnumAdapters(Factory, 0, &Adapter);
        ok(hr == S_OK, "EnumAdapters(0) returned 0x%lx\n", hr);
        if (SUCCEEDED(hr))
        {
            CheckBasicRender(Adapter, "adapter 0");
            IDXGIAdapter_Release(Adapter);
        }
        CheckDevice(D3D_DRIVER_TYPE_HARDWARE, "HARDWARE", TRUE);
    }
    else
    {
        skip("The first display is not a Bochs one\n");
    }

    IDXGIFactory1_Release(Factory);
}
