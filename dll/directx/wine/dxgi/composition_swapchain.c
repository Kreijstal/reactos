/*
 * Composition surfaces and the swapchains that present to them
 *
 * Copyright 2026 OpenTerminal contributors
 * Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "dxgi_private.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(dxgi);

/* There is no compositor process here, so a presented frame is read back to
 * system memory, and dcomp draws it to the target window. The surfaces are
 * shared by the modules of one process: a handle carries the id of its
 * surface, and all users of the id find the same object. */
struct composition_surface
{
    IWineDXGICompositionSurface IWineDXGICompositionSurface_iface;
    LONG refcount;              /* Protected by composition_surfaces_cs */
    struct list entry;
    LUID id;
    CRITICAL_SECTION cs;
    const void *producer;       /* The swapchain that owns the content */
    struct list subscribers;
    struct wine_composition_frame frame;
    DWORD *pixels;
};

struct composition_subscriber
{
    struct list entry;
    HANDLE event;
};

static struct list composition_surfaces = LIST_INIT(composition_surfaces);

static CRITICAL_SECTION composition_surfaces_cs;
static CRITICAL_SECTION_DEBUG composition_surfaces_cs_debug =
{
    0, 0, &composition_surfaces_cs,
    {&composition_surfaces_cs_debug.ProcessLocksList, &composition_surfaces_cs_debug.ProcessLocksList},
    0, 0, {(DWORD_PTR)(__FILE__ ": composition_surfaces_cs")}
};
static CRITICAL_SECTION composition_surfaces_cs = {&composition_surfaces_cs_debug, -1, 0, 0, 0, 0};

static inline struct composition_surface *impl_from_IWineDXGICompositionSurface(
        IWineDXGICompositionSurface *iface)
{
    return CONTAINING_RECORD(iface, struct composition_surface, IWineDXGICompositionSurface_iface);
}

static HRESULT STDMETHODCALLTYPE composition_surface_QueryInterface(IWineDXGICompositionSurface *iface,
        REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IWineDXGICompositionSurface)
            || IsEqualGUID(iid, &IID_IUnknown))
    {
        IWineDXGICompositionSurface_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE composition_surface_AddRef(IWineDXGICompositionSurface *iface)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);
    ULONG refcount;

    EnterCriticalSection(&composition_surfaces_cs);
    refcount = ++surface->refcount;
    LeaveCriticalSection(&composition_surfaces_cs);
    return refcount;
}

static ULONG STDMETHODCALLTYPE composition_surface_Release(IWineDXGICompositionSurface *iface)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);
    struct composition_subscriber *subscriber, *next;
    ULONG refcount;

    EnterCriticalSection(&composition_surfaces_cs);
    if (!(refcount = --surface->refcount))
        list_remove(&surface->entry);
    LeaveCriticalSection(&composition_surfaces_cs);

    if (!refcount)
    {
        LIST_FOR_EACH_ENTRY_SAFE(subscriber, next, &surface->subscribers, struct composition_subscriber, entry)
            free(subscriber);
        DeleteCriticalSection(&surface->cs);
        free(surface->pixels);
        free(surface);
    }
    return refcount;
}

static HRESULT STDMETHODCALLTYPE composition_surface_map(IWineDXGICompositionSurface *iface,
        struct wine_composition_frame *frame)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);

    EnterCriticalSection(&surface->cs);
    *frame = surface->frame;
    return frame->pixels ? S_OK : S_FALSE;
}

static void STDMETHODCALLTYPE composition_surface_unmap(IWineDXGICompositionSurface *iface)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);

    LeaveCriticalSection(&surface->cs);
}

static HRESULT STDMETHODCALLTYPE composition_surface_subscribe(IWineDXGICompositionSurface *iface, HANDLE event)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);
    struct composition_subscriber *subscriber;

    if (!(subscriber = malloc(sizeof(*subscriber))))
        return E_OUTOFMEMORY;
    subscriber->event = event;

    EnterCriticalSection(&surface->cs);
    list_add_tail(&surface->subscribers, &subscriber->entry);
    LeaveCriticalSection(&surface->cs);
    return S_OK;
}

static void STDMETHODCALLTYPE composition_surface_unsubscribe(IWineDXGICompositionSurface *iface, HANDLE event)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);
    struct composition_subscriber *subscriber;

    EnterCriticalSection(&surface->cs);
    LIST_FOR_EACH_ENTRY(subscriber, &surface->subscribers, struct composition_subscriber, entry)
    {
        if (subscriber->event != event)
            continue;
        list_remove(&subscriber->entry);
        free(subscriber);
        break;
    }
    LeaveCriticalSection(&surface->cs);
}

static const IWineDXGICompositionSurfaceVtbl composition_surface_vtbl =
{
    composition_surface_QueryInterface,
    composition_surface_AddRef,
    composition_surface_Release,
    composition_surface_map,
    composition_surface_unmap,
    composition_surface_subscribe,
    composition_surface_unsubscribe,
};

/* An id of 0 always creates a new surface, which no handle refers to. */
static HRESULT composition_surface_get(const LUID *id, IWineDXGICompositionSurface **out)
{
    struct composition_surface *surface;

    EnterCriticalSection(&composition_surfaces_cs);

    if (id->LowPart || id->HighPart)
    {
        LIST_FOR_EACH_ENTRY(surface, &composition_surfaces, struct composition_surface, entry)
        {
            if (surface->id.LowPart != id->LowPart || surface->id.HighPart != id->HighPart)
                continue;
            ++surface->refcount;
            *out = &surface->IWineDXGICompositionSurface_iface;
            LeaveCriticalSection(&composition_surfaces_cs);
            return S_OK;
        }
    }

    if (!(surface = calloc(1, sizeof(*surface))))
    {
        LeaveCriticalSection(&composition_surfaces_cs);
        return E_OUTOFMEMORY;
    }
    surface->IWineDXGICompositionSurface_iface.lpVtbl = &composition_surface_vtbl;
    surface->refcount = 1;
    surface->id = *id;
    InitializeCriticalSection(&surface->cs);
    list_init(&surface->subscribers);
    list_add_tail(&composition_surfaces, &surface->entry);
    *out = &surface->IWineDXGICompositionSurface_iface;

    LeaveCriticalSection(&composition_surfaces_cs);
    return S_OK;
}

HRESULT composition_surface_open(HANDLE handle, DWORD access, IWineDXGICompositionSurface **surface)
{
    const struct wine_composition_surface_header *header;
    struct wine_composition_surface_header info;

    *surface = NULL;

    if (!(header = MapViewOfFile(handle, access, 0, 0, sizeof(*header))))
        return HRESULT_FROM_WIN32(GetLastError());
    info = *header;
    UnmapViewOfFile(header);

    if (info.magic != WINE_COMPOSITION_SURFACE_MAGIC)
    {
        WARN("Handle %p is not a composition surface.\n", handle);
        return HRESULT_FROM_WIN32(ERROR_INVALID_HANDLE);
    }
    if (info.process_id != GetCurrentProcessId())
    {
        FIXME("Composition surface %p belongs to process %#lx.\n", handle, info.process_id);
        return E_NOTIMPL;
    }

    return composition_surface_get(&info.id, surface);
}

struct composition_swapchain
{
    IDXGISwapChain2 IDXGISwapChain2_iface;
    IWineDXGICompositionSwapChain IWineDXGICompositionSwapChain_iface;
    LONG refcount;
    CRITICAL_SECTION lock;
    struct wined3d_private_store private_store;
    IWineDXGIFactory *factory;
    IDXGIDevice *device;
    IDXGIOutput *restrict_to_output;
    IWineDXGICompositionSurface *surface;
    IDXGISurface *buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    ULONG buffer_ref_baseline[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    ID3D11Texture2D *staging;
    DXGI_SWAP_CHAIN_DESC1 desc;
    DXGI_RGBA background;
    DXGI_MATRIX_3X2_F matrix;
    DXGI_MODE_ROTATION rotation;
    HANDLE latency_semaphore;
    UINT source_width;
    UINT source_height;
    UINT present_count;
    BOOL has_frame;             /* The surface has a frame with the current size */
    UINT maximum_frame_latency;
};

static inline struct composition_swapchain *impl_from_IDXGISwapChain2(IDXGISwapChain2 *iface)
{
    return CONTAINING_RECORD(iface, struct composition_swapchain, IDXGISwapChain2_iface);
}

static inline struct composition_swapchain *impl_from_IWineDXGICompositionSwapChain(
        IWineDXGICompositionSwapChain *iface)
{
    return CONTAINING_RECORD(iface, struct composition_swapchain,
            IWineDXGICompositionSwapChain_iface);
}

static BOOL composition_surface_bind(IWineDXGICompositionSurface *iface, const void *producer)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);
    BOOL ret;

    EnterCriticalSection(&surface->cs);
    if ((ret = !surface->producer))
        surface->producer = producer;
    LeaveCriticalSection(&surface->cs);
    return ret;
}

/* The last frame stays visible for as long as something shows the surface. */
static void composition_surface_unbind(IWineDXGICompositionSurface *iface, const void *producer)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(iface);

    EnterCriticalSection(&surface->cs);
    if (surface->producer == producer)
        surface->producer = NULL;
    LeaveCriticalSection(&surface->cs);
}

static void composition_swapchain_release_buffers(IDXGISurface **buffers, UINT count)
{
    UINT i;

    for (i = 0; i < count; ++i)
    {
        if (!buffers[i])
            continue;
        IDXGISurface_Release(buffers[i]);
        buffers[i] = NULL;
    }
}

static HRESULT composition_swapchain_create_buffers(struct composition_swapchain *swapchain,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGISurface **buffers, ULONG *baselines,
        ID3D11Texture2D **staging)
{
    D3D11_TEXTURE2D_DESC texture_desc;
    DXGI_SURFACE_DESC surface_desc;
    ID3D11Texture2D *texture;
    ID3D11Device *device;
    HRESULT hr;
    UINT i;

    memset(buffers, 0, sizeof(*buffers) * DXGI_MAX_SWAP_CHAIN_BUFFERS);
    *staging = NULL;

    surface_desc.Width = desc->Width;
    surface_desc.Height = desc->Height;
    surface_desc.Format = desc->Format;
    surface_desc.SampleDesc = desc->SampleDesc;

    if (FAILED(hr = IDXGIDevice_CreateSurface(swapchain->device, &surface_desc, desc->BufferCount,
            desc->BufferUsage | DXGI_USAGE_BACK_BUFFER, NULL, buffers)))
    {
        memset(buffers, 0, sizeof(*buffers) * DXGI_MAX_SWAP_CHAIN_BUFFERS);
        return hr;
    }

    if (SUCCEEDED(hr = IDXGISurface_QueryInterface(buffers[0], &IID_ID3D11Texture2D, (void **)&texture)))
    {
        ID3D11Texture2D_GetDesc(texture, &texture_desc);
        texture_desc.Usage = D3D11_USAGE_STAGING;
        texture_desc.BindFlags = 0;
        texture_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        texture_desc.MiscFlags = 0;
        ID3D11Texture2D_GetDevice(texture, &device);
        hr = ID3D11Device_CreateTexture2D(device, &texture_desc, NULL, staging);
        ID3D11Device_Release(device);
        ID3D11Texture2D_Release(texture);
    }
    if (FAILED(hr))
    {
        composition_swapchain_release_buffers(buffers, desc->BufferCount);
        return hr;
    }

    for (i = 0; i < desc->BufferCount; ++i)
    {
        baselines[i] = IDXGISurface_AddRef(buffers[i]);
        IDXGISurface_Release(buffers[i]);
    }
    return S_OK;
}

static void composition_swapchain_copy_rect(const struct composition_swapchain *swapchain,
        DWORD *pixels, const D3D11_MAPPED_SUBRESOURCE *map, const RECT *rect)
{
    const DWORD alpha = swapchain->desc.AlphaMode == DXGI_ALPHA_MODE_PREMULTIPLIED ? 0 : 0xff000000;
    const BOOL swap = swapchain->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
    const DWORD *src;
    DWORD *dst, c;
    LONG x, y;

    for (y = rect->top; y < rect->bottom; ++y)
    {
        src = (const DWORD *)((const BYTE *)map->pData + y * map->RowPitch);
        dst = pixels + y * swapchain->desc.Width;
        for (x = rect->left; x < rect->right; ++x)
        {
            c = src[x];
            if (swap)
                c = (c & 0xff00ff00) | ((c >> 16) & 0xff) | ((c & 0xff) << 16);
            dst[x] = c | alpha;
        }
    }
}

static void composition_swapchain_scroll(const struct composition_swapchain *swapchain,
        DWORD *pixels, const RECT *scroll, const POINT *offset)
{
    const LONG pitch = swapchain->desc.Width;
    const size_t size = (scroll->right - scroll->left) * sizeof(*pixels);
    LONG count = scroll->bottom - scroll->top, i, y;

    for (i = 0; i < count; ++i)
    {
        y = scroll->top + (offset->y > 0 ? count - 1 - i : i);
        memmove(&pixels[y * pitch + scroll->left],
                &pixels[(y - offset->y) * pitch + scroll->left - offset->x], size);
    }
}

static BOOL composition_swapchain_validate_rect(const struct composition_swapchain *swapchain, const RECT *rect)
{
    return rect->left >= 0 && rect->top >= 0 && rect->left < rect->right && rect->top < rect->bottom
            && rect->right <= swapchain->desc.Width && rect->bottom <= swapchain->desc.Height;
}

static BOOL composition_swapchain_validate_parameters(const struct composition_swapchain *swapchain,
        const DXGI_PRESENT_PARAMETERS *parameters)
{
    RECT source;
    UINT i;

    if (parameters->DirtyRectsCount && !parameters->pDirtyRects)
        return FALSE;
    for (i = 0; i < parameters->DirtyRectsCount; ++i)
    {
        if (!composition_swapchain_validate_rect(swapchain, &parameters->pDirtyRects[i]))
            return FALSE;
    }
    if (!parameters->pScrollRect != !parameters->pScrollOffset)
        return FALSE;
    if (parameters->pScrollRect)
    {
        source = *parameters->pScrollRect;
        if (!composition_swapchain_validate_rect(swapchain, &source))
            return FALSE;
        OffsetRect(&source, -parameters->pScrollOffset->x, -parameters->pScrollOffset->y);
        if (!composition_swapchain_validate_rect(swapchain, &source))
            return FALSE;
    }
    return TRUE;
}

/* Make the content of the back buffer the frame of the surface. What is not
 * dirty comes from the previous frame, as with the flip presentation model. */
static HRESULT composition_swapchain_publish(struct composition_swapchain *swapchain,
        const DXGI_PRESENT_PARAMETERS *parameters)
{
    struct composition_surface *surface = impl_from_IWineDXGICompositionSurface(swapchain->surface);
    struct composition_subscriber *subscriber;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *texture;
    ID3D11Device *device;
    BOOL incremental;
    RECT full;
    HRESULT hr;
    UINT i;

    if (FAILED(hr = IDXGISurface_QueryInterface(swapchain->buffers[0], &IID_ID3D11Texture2D, (void **)&texture)))
        return hr;
    ID3D11Texture2D_GetDevice(texture, &device);
    ID3D11Device_GetImmediateContext(device, &context);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)swapchain->staging, (ID3D11Resource *)texture);
    ID3D11Texture2D_Release(texture);

    if (SUCCEEDED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)swapchain->staging,
            0, D3D11_MAP_READ, 0, &map)))
    {
        EnterCriticalSection(&surface->cs);

        incremental = swapchain->has_frame;
        if (!incremental)
        {
            free(surface->pixels);
            memset(&surface->frame, 0, sizeof(surface->frame));
            if (!(surface->pixels = calloc(swapchain->desc.Height, swapchain->desc.Width * sizeof(*surface->pixels))))
                hr = E_OUTOFMEMORY;
            swapchain->has_frame = SUCCEEDED(hr);
        }

        if (SUCCEEDED(hr))
        {
            if (incremental && parameters && parameters->pScrollRect)
                composition_swapchain_scroll(swapchain, surface->pixels,
                        parameters->pScrollRect, parameters->pScrollOffset);
            if (incremental && parameters && parameters->DirtyRectsCount)
            {
                for (i = 0; i < parameters->DirtyRectsCount; ++i)
                    composition_swapchain_copy_rect(swapchain, surface->pixels, &map, &parameters->pDirtyRects[i]);
            }
            else if (!incremental || !parameters || !parameters->pScrollRect)
            {
                SetRect(&full, 0, 0, swapchain->desc.Width, swapchain->desc.Height);
                composition_swapchain_copy_rect(swapchain, surface->pixels, &map, &full);
            }

            surface->frame.pixels = surface->pixels;
            surface->frame.width = swapchain->source_width;
            surface->frame.height = swapchain->source_height;
            surface->frame.pitch = swapchain->desc.Width * sizeof(*surface->pixels);
            surface->frame.opaque = swapchain->desc.AlphaMode != DXGI_ALPHA_MODE_PREMULTIPLIED;
            surface->frame.transform = swapchain->matrix;

            LIST_FOR_EACH_ENTRY(subscriber, &surface->subscribers, struct composition_subscriber, entry)
                SetEvent(subscriber->event);
        }

        LeaveCriticalSection(&surface->cs);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)swapchain->staging, 0);
    }

    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return hr;
}

static BOOL composition_swapchain_buffers_referenced(struct composition_swapchain *swapchain)
{
    ULONG refcount;
    UINT i;

    for (i = 0; i < swapchain->desc.BufferCount; ++i)
    {
        refcount = IDXGISurface_AddRef(swapchain->buffers[i]);
        IDXGISurface_Release(swapchain->buffers[i]);
        if (refcount != swapchain->buffer_ref_baseline[i])
            return TRUE;
    }
    return FALSE;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_QueryInterface(IDXGISwapChain2 *iface,
        REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDXGIObject)
            || IsEqualIID(iid, &IID_IDXGIDeviceSubObject)
            || IsEqualIID(iid, &IID_IDXGISwapChain)
            || IsEqualIID(iid, &IID_IDXGISwapChain1)
            || IsEqualIID(iid, &IID_IDXGISwapChain2))
    {
        IDXGISwapChain2_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    if (IsEqualIID(iid, &IID_IWineDXGICompositionSwapChain))
    {
        IDXGISwapChain2_AddRef(iface);
        *out = &impl_from_IDXGISwapChain2(iface)->IWineDXGICompositionSwapChain_iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE composition_swapchain_AddRef(IDXGISwapChain2 *iface)
{
    return InterlockedIncrement(&impl_from_IDXGISwapChain2(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE composition_swapchain_Release(IDXGISwapChain2 *iface)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);
    ULONG refcount = InterlockedDecrement(&swapchain->refcount);

    if (!refcount)
    {
        composition_surface_unbind(swapchain->surface, swapchain);
        IWineDXGICompositionSurface_Release(swapchain->surface);
        composition_swapchain_release_buffers(swapchain->buffers, swapchain->desc.BufferCount);
        ID3D11Texture2D_Release(swapchain->staging);
        if (swapchain->restrict_to_output) IDXGIOutput_Release(swapchain->restrict_to_output);
        IDXGIDevice_Release(swapchain->device);
        IWineDXGIFactory_Release(swapchain->factory);
        CloseHandle(swapchain->latency_semaphore);
        wined3d_private_store_cleanup(&swapchain->private_store);
        DeleteCriticalSection(&swapchain->lock);
        free(swapchain);
    }
    return refcount;
}

static HRESULT STDMETHODCALLTYPE composition_private_QueryInterface(
        IWineDXGICompositionSwapChain *iface, REFIID iid, void **out)
{
    return composition_swapchain_QueryInterface(
            &impl_from_IWineDXGICompositionSwapChain(iface)->IDXGISwapChain2_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE composition_private_AddRef(IWineDXGICompositionSwapChain *iface)
{
    return composition_swapchain_AddRef(
            &impl_from_IWineDXGICompositionSwapChain(iface)->IDXGISwapChain2_iface);
}

static ULONG STDMETHODCALLTYPE composition_private_Release(IWineDXGICompositionSwapChain *iface)
{
    return composition_swapchain_Release(
            &impl_from_IWineDXGICompositionSwapChain(iface)->IDXGISwapChain2_iface);
}

static HRESULT STDMETHODCALLTYPE composition_private_get_composition_surface(
        IWineDXGICompositionSwapChain *iface, IWineDXGICompositionSurface **surface)
{
    struct composition_swapchain *swapchain = impl_from_IWineDXGICompositionSwapChain(iface);

    *surface = swapchain->surface;
    IWineDXGICompositionSurface_AddRef(*surface);
    return S_OK;
}

static const IWineDXGICompositionSwapChainVtbl composition_private_vtbl =
{
    composition_private_QueryInterface,
    composition_private_AddRef,
    composition_private_Release,
    composition_private_get_composition_surface,
};

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetPrivateData(IDXGISwapChain2 *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    return dxgi_set_private_data(&impl_from_IDXGISwapChain2(iface)->private_store,
            guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetPrivateDataInterface(IDXGISwapChain2 *iface,
        REFGUID guid, const IUnknown *object)
{
    return dxgi_set_private_data_interface(&impl_from_IDXGISwapChain2(iface)->private_store,
            guid, object);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetPrivateData(IDXGISwapChain2 *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    return dxgi_get_private_data(&impl_from_IDXGISwapChain2(iface)->private_store,
            guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetParent(IDXGISwapChain2 *iface,
        REFIID iid, void **parent)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    return IWineDXGIFactory_QueryInterface(swapchain->factory, iid, parent);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetDevice(IDXGISwapChain2 *iface,
        REFIID iid, void **device)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    return IDXGIDevice_QueryInterface(swapchain->device, iid, device);
}

static HRESULT composition_swapchain_present(struct composition_swapchain *swapchain,
        UINT sync_interval, UINT flags, const DXGI_PRESENT_PARAMETERS *parameters)
{
    HRESULT hr;

    TRACE("swapchain %p, sync_interval %u, flags %#x, parameters %p.\n",
            swapchain, sync_interval, flags, parameters);

    if (sync_interval > 4)
        return DXGI_ERROR_INVALID_CALL;
    if (flags & ~(DXGI_PRESENT_TEST | DXGI_PRESENT_RESTART | DXGI_PRESENT_DO_NOT_WAIT))
        FIXME("Unimplemented flags %#x.\n", flags);
    if (flags & DXGI_PRESENT_TEST)
        return S_OK;

    EnterCriticalSection(&swapchain->lock);
    if (parameters && !composition_swapchain_validate_parameters(swapchain, parameters))
        hr = DXGI_ERROR_INVALID_CALL;
    else
        hr = composition_swapchain_publish(swapchain, parameters);
    if (SUCCEEDED(hr))
    {
        ++swapchain->present_count;
        /* The frame does not wait for anything any more. */
        if (!ReleaseSemaphore(swapchain->latency_semaphore, 1, NULL)
                && GetLastError() != ERROR_TOO_MANY_POSTS)
            WARN("Failed to signal frame latency semaphore, error %lu.\n", GetLastError());
    }
    LeaveCriticalSection(&swapchain->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_Present(IDXGISwapChain2 *iface,
        UINT sync_interval, UINT flags)
{
    return composition_swapchain_present(impl_from_IDXGISwapChain2(iface), sync_interval, flags, NULL);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetBuffer(IDXGISwapChain2 *iface,
        UINT buffer_idx, REFIID iid, void **surface)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);
    HRESULT hr;

    if (!surface) return DXGI_ERROR_INVALID_CALL;
    *surface = NULL;

    EnterCriticalSection(&swapchain->lock);
    if (buffer_idx >= swapchain->desc.BufferCount)
        hr = DXGI_ERROR_INVALID_CALL;
    else
        hr = IDXGISurface_QueryInterface(swapchain->buffers[buffer_idx], iid, surface);
    LeaveCriticalSection(&swapchain->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetFullscreenState(IDXGISwapChain2 *iface,
        BOOL fullscreen, IDXGIOutput *target)
{
    return fullscreen ? DXGI_ERROR_INVALID_CALL : S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetFullscreenState(IDXGISwapChain2 *iface,
        BOOL *fullscreen, IDXGIOutput **target)
{
    if (!fullscreen && !target) return DXGI_ERROR_INVALID_CALL;
    if (fullscreen) *fullscreen = FALSE;
    if (target) *target = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetDesc1(IDXGISwapChain2 *iface,
        DXGI_SWAP_CHAIN_DESC1 *desc)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!desc) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *desc = swapchain->desc;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetDesc(IDXGISwapChain2 *iface,
        DXGI_SWAP_CHAIN_DESC *desc)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!desc) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    memset(desc, 0, sizeof(*desc));
    desc->BufferDesc.Width = swapchain->desc.Width;
    desc->BufferDesc.Height = swapchain->desc.Height;
    desc->BufferDesc.Format = swapchain->desc.Format;
    desc->SampleDesc = swapchain->desc.SampleDesc;
    desc->BufferUsage = swapchain->desc.BufferUsage;
    desc->BufferCount = swapchain->desc.BufferCount;
    desc->OutputWindow = NULL;
    desc->Windowed = TRUE;
    desc->SwapEffect = swapchain->desc.SwapEffect;
    desc->Flags = swapchain->desc.Flags;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static BOOL composition_swapchain_validate_desc(const DXGI_SWAP_CHAIN_DESC1 *desc)
{
    if (!dxgi_validate_swapchain_desc(desc) || !desc->Width || !desc->Height
            || desc->SwapEffect < DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
            || desc->AlphaMode == DXGI_ALPHA_MODE_STRAIGHT)
    {
        WARN("Invalid description: size %ux%u, swap effect %#x, alpha mode %#x.\n",
                desc->Width, desc->Height, desc->SwapEffect, desc->AlphaMode);
        return FALSE;
    }
    return TRUE;
}

static BOOL composition_swapchain_is_supported_format(DXGI_FORMAT format)
{
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM || format == DXGI_FORMAT_R8G8B8A8_UNORM)
        return TRUE;
    FIXME("Unsupported format %#x.\n", format);
    return FALSE;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_ResizeBuffers(IDXGISwapChain2 *iface,
        UINT buffer_count, UINT width, UINT height, DXGI_FORMAT format, UINT flags)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);
    IDXGISurface *new_buffers[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    ULONG new_baselines[DXGI_MAX_SWAP_CHAIN_BUFFERS];
    ID3D11Texture2D *new_staging;
    DXGI_SWAP_CHAIN_DESC1 desc;
    HRESULT hr;

    TRACE("iface %p, buffer_count %u, width %u, height %u, format %#x, flags %#x.\n",
            iface, buffer_count, width, height, format, flags);

    EnterCriticalSection(&swapchain->lock);
    if (composition_swapchain_buffers_referenced(swapchain))
    {
        LeaveCriticalSection(&swapchain->lock);
        return DXGI_ERROR_INVALID_CALL;
    }

    desc = swapchain->desc;
    if (buffer_count) desc.BufferCount = buffer_count;
    if (width) desc.Width = width;
    if (height) desc.Height = height;
    if (format != DXGI_FORMAT_UNKNOWN) desc.Format = format;
    desc.Flags = flags;
    if ((swapchain->desc.Flags ^ flags) & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
    {
        LeaveCriticalSection(&swapchain->lock);
        return E_INVALIDARG;
    }
    if (!composition_swapchain_validate_desc(&desc))
    {
        LeaveCriticalSection(&swapchain->lock);
        return DXGI_ERROR_INVALID_CALL;
    }

    if (!composition_swapchain_is_supported_format(desc.Format))
    {
        LeaveCriticalSection(&swapchain->lock);
        return DXGI_ERROR_UNSUPPORTED;
    }

    if (FAILED(hr = composition_swapchain_create_buffers(swapchain, &desc,
            new_buffers, new_baselines, &new_staging)))
    {
        LeaveCriticalSection(&swapchain->lock);
        return hr;
    }

    composition_swapchain_release_buffers(swapchain->buffers, swapchain->desc.BufferCount);
    ID3D11Texture2D_Release(swapchain->staging);
    memcpy(swapchain->buffers, new_buffers, sizeof(new_buffers));
    memcpy(swapchain->buffer_ref_baseline, new_baselines, sizeof(new_baselines));
    swapchain->staging = new_staging;
    swapchain->desc = desc;
    swapchain->has_frame = FALSE;
    swapchain->source_width = desc.Width;
    swapchain->source_height = desc.Height;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_ResizeTarget(IDXGISwapChain2 *iface,
        const DXGI_MODE_DESC *target_mode_desc)
{
    return DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetContainingOutput(IDXGISwapChain2 *iface,
        IDXGIOutput **output)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!output) return DXGI_ERROR_INVALID_CALL;
    *output = swapchain->restrict_to_output;
    if (!*output) return DXGI_ERROR_UNSUPPORTED;
    IDXGIOutput_AddRef(*output);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetFrameStatistics(IDXGISwapChain2 *iface,
        DXGI_FRAME_STATISTICS *stats)
{
    if (!stats) return DXGI_ERROR_INVALID_CALL;
    memset(stats, 0, sizeof(*stats));
    return DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetLastPresentCount(IDXGISwapChain2 *iface,
        UINT *present_count)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!present_count) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *present_count = swapchain->present_count;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetFullscreenDesc(IDXGISwapChain2 *iface,
        DXGI_SWAP_CHAIN_FULLSCREEN_DESC *desc)
{
    if (!desc) return DXGI_ERROR_INVALID_CALL;
    memset(desc, 0, sizeof(*desc));
    desc->Windowed = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetHwnd(IDXGISwapChain2 *iface, HWND *hwnd)
{
    if (!hwnd) return DXGI_ERROR_INVALID_CALL;
    *hwnd = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetCoreWindow(IDXGISwapChain2 *iface,
        REFIID iid, void **window)
{
    if (!window) return DXGI_ERROR_INVALID_CALL;
    *window = NULL;
    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_Present1(IDXGISwapChain2 *iface,
        UINT sync_interval, UINT flags, const DXGI_PRESENT_PARAMETERS *parameters)
{
    return composition_swapchain_present(impl_from_IDXGISwapChain2(iface), sync_interval, flags, parameters);
}

static BOOL STDMETHODCALLTYPE composition_swapchain_IsTemporaryMonoSupported(IDXGISwapChain2 *iface)
{
    return FALSE;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetRestrictToOutput(IDXGISwapChain2 *iface,
        IDXGIOutput **output)
{
    return composition_swapchain_GetContainingOutput(iface, output);
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetBackgroundColor(IDXGISwapChain2 *iface,
        const DXGI_RGBA *color)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!color) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    swapchain->background = *color;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetBackgroundColor(IDXGISwapChain2 *iface,
        DXGI_RGBA *color)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!color) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *color = swapchain->background;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetRotation(IDXGISwapChain2 *iface,
        DXGI_MODE_ROTATION rotation)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (rotation < DXGI_MODE_ROTATION_IDENTITY || rotation > DXGI_MODE_ROTATION_ROTATE270)
        return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    swapchain->rotation = rotation;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetRotation(IDXGISwapChain2 *iface,
        DXGI_MODE_ROTATION *rotation)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!rotation) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *rotation = swapchain->rotation;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetSourceSize(IDXGISwapChain2 *iface,
        UINT width, UINT height)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    EnterCriticalSection(&swapchain->lock);
    if (!width || !height || width > swapchain->desc.Width || height > swapchain->desc.Height)
    {
        LeaveCriticalSection(&swapchain->lock);
        return DXGI_ERROR_INVALID_CALL;
    }
    swapchain->source_width = width;
    swapchain->source_height = height;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetSourceSize(IDXGISwapChain2 *iface,
        UINT *width, UINT *height)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!width || !height) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *width = swapchain->source_width;
    *height = swapchain->source_height;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetMaximumFrameLatency(IDXGISwapChain2 *iface,
        UINT maximum_latency)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);
    UINT old_latency;
    UINT i;

    if (!(swapchain->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT)
            || !maximum_latency || maximum_latency > DXGI_FRAME_LATENCY_MAX)
        return DXGI_ERROR_INVALID_CALL;

    EnterCriticalSection(&swapchain->lock);
    old_latency = swapchain->maximum_frame_latency;
    if (maximum_latency > old_latency)
        ReleaseSemaphore(swapchain->latency_semaphore, maximum_latency - old_latency, NULL);
    else
        for (i = maximum_latency; i < old_latency; ++i)
            WaitForSingleObject(swapchain->latency_semaphore, 0);
    swapchain->maximum_frame_latency = maximum_latency;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetMaximumFrameLatency(IDXGISwapChain2 *iface,
        UINT *maximum_latency)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!maximum_latency) return DXGI_ERROR_INVALID_CALL;
    if (!(swapchain->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *maximum_latency = swapchain->maximum_frame_latency;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HANDLE STDMETHODCALLTYPE composition_swapchain_GetFrameLatencyWaitableObject(
        IDXGISwapChain2 *iface)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);
    HANDLE handle = NULL;

    if (!(swapchain->desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))
        return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), swapchain->latency_semaphore, GetCurrentProcess(),
            &handle, 0, FALSE, DUPLICATE_SAME_ACCESS))
        WARN("Failed to duplicate frame latency semaphore, error %lu.\n", GetLastError());
    return handle;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_SetMatrixTransform(IDXGISwapChain2 *iface,
        const DXGI_MATRIX_3X2_F *matrix)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    /* Only scale and translation are allowed. They apply from the next Present() on. */
    if (!matrix || matrix->_12 != 0.0f || matrix->_21 != 0.0f)
        return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    swapchain->matrix = *matrix;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE composition_swapchain_GetMatrixTransform(IDXGISwapChain2 *iface,
        DXGI_MATRIX_3X2_F *matrix)
{
    struct composition_swapchain *swapchain = impl_from_IDXGISwapChain2(iface);

    if (!matrix) return DXGI_ERROR_INVALID_CALL;
    EnterCriticalSection(&swapchain->lock);
    *matrix = swapchain->matrix;
    LeaveCriticalSection(&swapchain->lock);
    return S_OK;
}

static const IDXGISwapChain2Vtbl composition_swapchain_vtbl =
{
    composition_swapchain_QueryInterface,
    composition_swapchain_AddRef,
    composition_swapchain_Release,
    composition_swapchain_SetPrivateData,
    composition_swapchain_SetPrivateDataInterface,
    composition_swapchain_GetPrivateData,
    composition_swapchain_GetParent,
    composition_swapchain_GetDevice,
    composition_swapchain_Present,
    composition_swapchain_GetBuffer,
    composition_swapchain_SetFullscreenState,
    composition_swapchain_GetFullscreenState,
    composition_swapchain_GetDesc,
    composition_swapchain_ResizeBuffers,
    composition_swapchain_ResizeTarget,
    composition_swapchain_GetContainingOutput,
    composition_swapchain_GetFrameStatistics,
    composition_swapchain_GetLastPresentCount,
    composition_swapchain_GetDesc1,
    composition_swapchain_GetFullscreenDesc,
    composition_swapchain_GetHwnd,
    composition_swapchain_GetCoreWindow,
    composition_swapchain_Present1,
    composition_swapchain_IsTemporaryMonoSupported,
    composition_swapchain_GetRestrictToOutput,
    composition_swapchain_SetBackgroundColor,
    composition_swapchain_GetBackgroundColor,
    composition_swapchain_SetRotation,
    composition_swapchain_GetRotation,
    composition_swapchain_SetSourceSize,
    composition_swapchain_GetSourceSize,
    composition_swapchain_SetMaximumFrameLatency,
    composition_swapchain_GetMaximumFrameLatency,
    composition_swapchain_GetFrameLatencyWaitableObject,
    composition_swapchain_SetMatrixTransform,
    composition_swapchain_GetMatrixTransform,
};

/* Without a surface handle the swapchain gets a surface of its own, which only
 * IDCompositionVisual::SetContent() can find. */
HRESULT composition_swapchain_create(IWineDXGIFactory *factory, IUnknown *device, HANDLE surface,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *restrict_to_output,
        IDXGISwapChain1 **swapchain)
{
    static const LUID anonymous;
    struct composition_swapchain *object;
    HRESULT hr;

    if (!swapchain)
        return DXGI_ERROR_INVALID_CALL;
    *swapchain = NULL;
    if (!device || !desc || !composition_swapchain_validate_desc(desc))
        return DXGI_ERROR_INVALID_CALL;
    if (!composition_swapchain_is_supported_format(desc->Format))
        return DXGI_ERROR_UNSUPPORTED;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    object->IDXGISwapChain2_iface.lpVtbl = &composition_swapchain_vtbl;
    object->IWineDXGICompositionSwapChain_iface.lpVtbl = &composition_private_vtbl;
    object->refcount = 1;
    object->desc = *desc;
    object->source_width = desc->Width;
    object->source_height = desc->Height;
    object->maximum_frame_latency = 1;
    object->matrix._11 = 1.0f;
    object->matrix._22 = 1.0f;
    object->rotation = DXGI_MODE_ROTATION_IDENTITY;

    if (FAILED(hr = IUnknown_QueryInterface(device, &IID_IDXGIDevice, (void **)&object->device)))
        goto fail;
    if (FAILED(hr = surface ? composition_surface_open(surface, FILE_MAP_WRITE, &object->surface)
            : composition_surface_get(&anonymous, &object->surface)))
        goto fail;
    if (!(object->latency_semaphore = CreateSemaphoreW(NULL, object->maximum_frame_latency,
            DXGI_FRAME_LATENCY_MAX, NULL)))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto fail;
    }
    if (FAILED(hr = composition_swapchain_create_buffers(object, desc,
            object->buffers, object->buffer_ref_baseline, &object->staging)))
        goto fail;
    if (!composition_surface_bind(object->surface, object))
    {
        WARN("The composition surface already has a swapchain.\n");
        hr = DXGI_ERROR_INVALID_CALL;
        goto fail;
    }

    InitializeCriticalSection(&object->lock);
    wined3d_private_store_init(&object->private_store);
    if ((object->restrict_to_output = restrict_to_output))
        IDXGIOutput_AddRef(restrict_to_output);
    object->factory = factory;
    IWineDXGIFactory_AddRef(factory);

    TRACE("Created swapchain %p.\n", object);
    *swapchain = (IDXGISwapChain1 *)&object->IDXGISwapChain2_iface;
    return S_OK;

fail:
    composition_swapchain_release_buffers(object->buffers, object->desc.BufferCount);
    if (object->staging)
        ID3D11Texture2D_Release(object->staging);
    if (object->latency_semaphore)
        CloseHandle(object->latency_semaphore);
    if (object->surface)
        IWineDXGICompositionSurface_Release(object->surface);
    if (object->device)
        IDXGIDevice_Release(object->device);
    free(object);
    return hr;
}
