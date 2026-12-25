/*
 * Copyright 2020 Nikolay Sivov for CodeWeavers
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

#include "initguid.h"
#include "dcomp_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(dcomp);

struct composition_device
{
    IDCompositionDevice IDCompositionDevice_iface;
    IDCompositionDesktopDevice IDCompositionDesktopDevice_iface;
    IUnknown *rendering_device;
    CRITICAL_SECTION lock;
    LONG ref;                   /* What the application holds */
    LONG object_refs;           /* One for each object, one for the device itself */
    struct list targets;
};

struct composition_target;

struct composition_surface
{
    IDCompositionSurface IDCompositionSurface_iface;
    struct composition_device *device;
    ID3D11Texture2D *texture;
    ID3D11Texture2D *staging;
    struct composition_bitmap *bitmap;
    CRITICAL_SECTION lock;
    RECT update;
    UINT width;
    UINT height;
    BOOL opaque;
    BOOL swap_channels;
    BOOL drawing;
    BOOL suspended;
    LONG ref;
};

struct composition_visual
{
    IDCompositionVisual2 IDCompositionVisual2_iface;
    struct composition_device *device;
    struct composition_visual *parent;
    struct composition_visual *first_child;
    struct composition_visual *last_child;
    struct composition_visual *previous;
    struct composition_visual *next;
    struct composition_target *root_target;
    IUnknown *content;
    struct composition_surface *local_surface;          /* Not referenced, content is */
    IWineDXGICompositionSurface *external_surface;
    IDCompositionEffectGroup *effect;
    D2D_MATRIX_3X2_F transform;
    D2D_RECT_F clip;
    float offset_x;
    float offset_y;
    enum DCOMPOSITION_BITMAP_INTERPOLATION_MODE interpolation_mode;
    enum DCOMPOSITION_BORDER_MODE border_mode;
    enum DCOMPOSITION_COMPOSITE_MODE composite_mode;
    enum DCOMPOSITION_OPACITY_MODE opacity_mode;
    enum DCOMPOSITION_BACKFACE_VISIBILITY backface_visibility;
    BOOL has_transform;
    BOOL has_clip;
    LONG graph_refs;
    LONG ref;
};

struct composition_effect_group
{
    IDCompositionEffectGroup IDCompositionEffectGroup_iface;
    struct composition_device *device;
    float opacity;
    LONG ref;
};

struct composition_target
{
    IDCompositionTarget IDCompositionTarget_iface;
    struct composition_device *device;
    struct composition_visual *root;
    struct composition_layer *layer;
    struct scene_node *pending;         /* Only during Commit() */
    LONG ref;
    struct list entry;
};

struct composition_handle_surface
{
    IUnknown IUnknown_iface;
    IWineDXGICompositionSurface *surface;
    LONG ref;
};

static inline struct composition_surface *surface_from_IDCompositionSurface(
        IDCompositionSurface *iface);

static inline struct composition_device *device_from_IDCompositionDevice(IDCompositionDevice *iface)
{
    return CONTAINING_RECORD(iface, struct composition_device, IDCompositionDevice_iface);
}

static inline struct composition_device *device_from_IDCompositionDesktopDevice(
        IDCompositionDesktopDevice *iface)
{
    return CONTAINING_RECORD(iface, struct composition_device, IDCompositionDesktopDevice_iface);
}

static inline struct composition_handle_surface *surface_from_IUnknown(IUnknown *iface)
{
    return CONTAINING_RECORD(iface, struct composition_handle_surface, IUnknown_iface);
}

static HRESULT STDMETHODCALLTYPE handle_surface_QueryInterface(IUnknown *iface, REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;

    if (IsEqualIID(iid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE handle_surface_AddRef(IUnknown *iface)
{
    struct composition_handle_surface *surface = surface_from_IUnknown(iface);
    return InterlockedIncrement(&surface->ref);
}

static ULONG STDMETHODCALLTYPE handle_surface_Release(IUnknown *iface)
{
    struct composition_handle_surface *surface = surface_from_IUnknown(iface);
    ULONG ref = InterlockedDecrement(&surface->ref);

    if (!ref)
    {
        IWineDXGICompositionSurface_Release(surface->surface);
        free(surface);
    }
    return ref;
}

static const IUnknownVtbl handle_surface_vtbl =
{
    handle_surface_QueryInterface,
    handle_surface_AddRef,
    handle_surface_Release,
};

static HRESULT get_wine_factory(struct composition_device *device, IWineDXGIFactory **factory)
{
    IDXGIDevice *dxgi_device;
    IDXGIAdapter *adapter;
    HRESULT hr;

    if (device->rendering_device && SUCCEEDED(IUnknown_QueryInterface(device->rendering_device,
            &IID_IDXGIDevice, (void **)&dxgi_device)))
    {
        if (SUCCEEDED(hr = IDXGIDevice_GetAdapter(dxgi_device, &adapter)))
        {
            hr = IDXGIAdapter_GetParent(adapter, &IID_IWineDXGIFactory, (void **)factory);
            IDXGIAdapter_Release(adapter);
        }
        IDXGIDevice_Release(dxgi_device);
        return hr;
    }
    return CreateDXGIFactory1(&IID_IWineDXGIFactory, (void **)factory);
}

static HRESULT create_handle_surface(struct composition_device *device, HANDLE handle, IUnknown **out)
{
    struct composition_handle_surface *surface;
    IWineDXGIFactory *factory;
    HRESULT hr;

    if (!out) return E_INVALIDARG;
    *out = NULL;

    if (!(surface = calloc(1, sizeof(*surface)))) return E_OUTOFMEMORY;
    if (SUCCEEDED(hr = get_wine_factory(device, &factory)))
    {
        hr = IWineDXGIFactory_open_composition_surface(factory, handle, &surface->surface);
        IWineDXGIFactory_Release(factory);
    }
    if (FAILED(hr))
    {
        free(surface);
        return hr;
    }

    surface->IUnknown_iface.lpVtbl = &handle_surface_vtbl;
    surface->ref = 1;
    *out = &surface->IUnknown_iface;
    return S_OK;
}

static void device_object_addref(struct composition_device *device)
{
    InterlockedIncrement(&device->object_refs);
}

static void device_object_release(struct composition_device *device, ULONG count)
{
    if (!count || InterlockedExchangeAdd(&device->object_refs, -(LONG)count) != (LONG)count)
        return;

    DeleteCriticalSection(&device->lock);
    if (device->rendering_device) IUnknown_Release(device->rendering_device);
    free(device);
}

static inline struct composition_surface *surface_from_IDCompositionSurface(
        IDCompositionSurface *iface)
{
    return CONTAINING_RECORD(iface, struct composition_surface, IDCompositionSurface_iface);
}

static HRESULT STDMETHODCALLTYPE surface_QueryInterface(IDCompositionSurface *iface,
        REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDCompositionSurface))
    {
        IDCompositionSurface_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE surface_AddRef(IDCompositionSurface *iface)
{
    return InterlockedIncrement(&surface_from_IDCompositionSurface(iface)->ref);
}

static ULONG STDMETHODCALLTYPE surface_Release(IDCompositionSurface *iface)
{
    struct composition_surface *surface = surface_from_IDCompositionSurface(iface);
    struct composition_device *device = surface->device;
    ULONG ref = InterlockedDecrement(&surface->ref);

    if (!ref)
    {
        ID3D11Texture2D_Release(surface->staging);
        ID3D11Texture2D_Release(surface->texture);
        if (surface->bitmap) composition_bitmap_release(surface->bitmap);
        DeleteCriticalSection(&surface->lock);
        free(surface);
        device_object_release(device, 1);
    }
    return ref;
}

static HRESULT STDMETHODCALLTYPE surface_BeginDraw(IDCompositionSurface *iface, const RECT *rect,
        REFIID iid, void **object, POINT *offset)
{
    struct composition_surface *surface = surface_from_IDCompositionSurface(iface);
    RECT update;
    HRESULT hr;

    if (!object || !offset) return E_INVALIDARG;
    *object = NULL;
    offset->x = offset->y = 0;
    if (rect) update = *rect;
    else SetRect(&update, 0, 0, surface->width, surface->height);
    if (update.left < 0 || update.top < 0 || update.right > (LONG)surface->width
            || update.bottom > (LONG)surface->height || IsRectEmpty(&update))
        return E_INVALIDARG;

    EnterCriticalSection(&surface->lock);
    if (surface->drawing)
        hr = DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED;
    else if (SUCCEEDED(hr = ID3D11Texture2D_QueryInterface(surface->texture, iid, object)))
    {
        /* Where to draw the upper left corner of the rectangle */
        offset->x = update.left;
        offset->y = update.top;
        surface->update = update;
        surface->drawing = TRUE;
        surface->suspended = FALSE;
    }
    LeaveCriticalSection(&surface->lock);
    return hr;
}

/* Copy what was drawn to the bitmap that the next Commit() takes. */
static HRESULT surface_read_back(struct composition_surface *surface)
{
    struct composition_bitmap *bitmap;
    const RECT *update = &surface->update;
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Device *device;
    const DWORD *src;
    D3D11_BOX box;
    DWORD *dst, c;
    HRESULT hr;
    LONG x, y;

    if (!surface->bitmap || surface->bitmap->ref > 1)
    {
        if (!(bitmap = composition_bitmap_create(surface->width, surface->height, surface->opaque)))
            return E_OUTOFMEMORY;
        if (surface->bitmap)
        {
            memcpy(bitmap->pixels, surface->bitmap->pixels,
                    (SIZE_T)surface->width * surface->height * sizeof(*bitmap->pixels));
            composition_bitmap_release(surface->bitmap);
        }
        surface->bitmap = bitmap;
    }

    box.left = update->left;
    box.top = update->top;
    box.front = 0;
    box.right = update->right;
    box.bottom = update->bottom;
    box.back = 1;

    ID3D11Texture2D_GetDevice(surface->texture, &device);
    ID3D11Device_GetImmediateContext(device, &context);
    ID3D11DeviceContext_CopySubresourceRegion(context, (ID3D11Resource *)surface->staging, 0,
            update->left, update->top, 0, (ID3D11Resource *)surface->texture, 0, &box);
    if (SUCCEEDED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)surface->staging,
            0, D3D11_MAP_READ, 0, &map)))
    {
        for (y = update->top; y < update->bottom; ++y)
        {
            src = (const DWORD *)((const BYTE *)map.pData + y * map.RowPitch);
            dst = surface->bitmap->pixels + (SIZE_T)y * surface->width;
            for (x = update->left; x < update->right; ++x)
            {
                c = src[x];
                if (surface->swap_channels)
                    c = (c & 0xff00ff00) | ((c >> 16) & 0xff) | ((c & 0xff) << 16);
                dst[x] = surface->opaque ? c | 0xff000000 : c;
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)surface->staging, 0);
    }
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return hr;
}

static HRESULT STDMETHODCALLTYPE surface_EndDraw(IDCompositionSurface *iface)
{
    struct composition_surface *surface = surface_from_IDCompositionSurface(iface);
    HRESULT hr;

    EnterCriticalSection(&surface->lock);
    if (!surface->drawing || surface->suspended)
        hr = DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    else
    {
        hr = surface_read_back(surface);
        surface->drawing = FALSE;
    }
    LeaveCriticalSection(&surface->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE surface_SuspendDraw(IDCompositionSurface *iface)
{
    struct composition_surface *surface = surface_from_IDCompositionSurface(iface);
    HRESULT hr = S_OK;

    EnterCriticalSection(&surface->lock);
    if (!surface->drawing || surface->suspended)
        hr = DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    else
        surface->suspended = TRUE;
    LeaveCriticalSection(&surface->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE surface_ResumeDraw(IDCompositionSurface *iface)
{
    struct composition_surface *surface = surface_from_IDCompositionSurface(iface);
    HRESULT hr = S_OK;

    EnterCriticalSection(&surface->lock);
    if (!surface->drawing || !surface->suspended)
        hr = DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    else
        surface->suspended = FALSE;
    LeaveCriticalSection(&surface->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE surface_Scroll(IDCompositionSurface *iface, const RECT *scroll,
        const RECT *clip, int offset_x, int offset_y)
{
    FIXME("iface %p, scroll %s, clip %s, offset %d,%d, not implemented.\n",
            iface, wine_dbgstr_rect(scroll), wine_dbgstr_rect(clip), offset_x, offset_y);
    return E_NOTIMPL;
}

static const IDCompositionSurfaceVtbl surface_vtbl =
{
    surface_QueryInterface,
    surface_AddRef,
    surface_Release,
    surface_BeginDraw,
    surface_EndDraw,
    surface_SuspendDraw,
    surface_ResumeDraw,
    surface_Scroll,
};

static HRESULT create_surface(struct composition_device *device, UINT width, UINT height,
        DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode, IDCompositionSurface **out)
{
    struct composition_surface *surface;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Device *d3d_device;
    HRESULT hr;

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!width || !height || (alpha_mode != DXGI_ALPHA_MODE_PREMULTIPLIED
            && alpha_mode != DXGI_ALPHA_MODE_IGNORE))
        return E_INVALIDARG;
    if (format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        FIXME("Unsupported format %#x.\n", format);
        return E_INVALIDARG;
    }
    if (!device->rendering_device || FAILED(IUnknown_QueryInterface(device->rendering_device,
            &IID_ID3D11Device, (void **)&d3d_device)))
    {
        FIXME("Rendering device %p is not a Direct3D 11 device.\n", device->rendering_device);
        return E_NOINTERFACE;
    }

    if (!(surface = calloc(1, sizeof(*surface))))
    {
        ID3D11Device_Release(d3d_device);
        return E_OUTOFMEMORY;
    }

    memset(&desc, 0, sizeof(desc));
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(d3d_device, &desc, NULL, &surface->texture)))
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(d3d_device, &desc, NULL, &surface->staging)))
            ID3D11Texture2D_Release(surface->texture);
    }
    ID3D11Device_Release(d3d_device);
    if (FAILED(hr))
    {
        free(surface);
        return hr;
    }

    surface->IDCompositionSurface_iface.lpVtbl = &surface_vtbl;
    surface->device = device;
    surface->width = width;
    surface->height = height;
    surface->opaque = alpha_mode == DXGI_ALPHA_MODE_IGNORE;
    surface->swap_channels = format == DXGI_FORMAT_R8G8B8A8_UNORM;
    surface->ref = 1;
    InitializeCriticalSection(&surface->lock);
    device_object_addref(device);
    *out = &surface->IDCompositionSurface_iface;
    return S_OK;
}

static inline struct composition_effect_group *effect_group_from_IDCompositionEffectGroup(
        IDCompositionEffectGroup *iface)
{
    return CONTAINING_RECORD(iface, struct composition_effect_group,
            IDCompositionEffectGroup_iface);
}

static HRESULT STDMETHODCALLTYPE effect_group_QueryInterface(IDCompositionEffectGroup *iface,
        REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDCompositionEffect)
            || IsEqualIID(iid, &IID_IDCompositionEffectGroup))
    {
        IDCompositionEffectGroup_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE effect_group_AddRef(IDCompositionEffectGroup *iface)
{
    return InterlockedIncrement(&effect_group_from_IDCompositionEffectGroup(iface)->ref);
}

static ULONG STDMETHODCALLTYPE effect_group_Release(IDCompositionEffectGroup *iface)
{
    struct composition_effect_group *group = effect_group_from_IDCompositionEffectGroup(iface);
    struct composition_device *device = group->device;
    ULONG ref = InterlockedDecrement(&group->ref);

    if (!ref)
    {
        free(group);
        device_object_release(device, 1);
    }
    return ref;
}

static HRESULT STDMETHODCALLTYPE effect_group_SetOpacityAnimation(IDCompositionEffectGroup *iface,
        IDCompositionAnimation *animation)
{
    FIXME("iface %p, animation %p, animations are not retained yet.\n", iface, animation);
    return animation ? E_NOTIMPL : S_OK;
}

static HRESULT STDMETHODCALLTYPE effect_group_SetOpacity(IDCompositionEffectGroup *iface,
        float opacity)
{
    struct composition_effect_group *group = effect_group_from_IDCompositionEffectGroup(iface);

    if (!isfinite(opacity) || opacity < 0.0f || opacity > 1.0f) return E_INVALIDARG;
    EnterCriticalSection(&group->device->lock);
    group->opacity = opacity;
    LeaveCriticalSection(&group->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE effect_group_SetTransform3D(IDCompositionEffectGroup *iface,
        IDCompositionTransform3D *transform)
{
    FIXME("iface %p, transform %p, effect transforms are not retained yet.\n", iface, transform);
    return transform ? E_NOTIMPL : S_OK;
}

static const IDCompositionEffectGroupVtbl effect_group_vtbl =
{
    effect_group_QueryInterface,
    effect_group_AddRef,
    effect_group_Release,
    effect_group_SetOpacityAnimation,
    effect_group_SetOpacity,
    effect_group_SetTransform3D,
};

static HRESULT create_effect_group(struct composition_device *device,
        IDCompositionEffectGroup **out)
{
    struct composition_effect_group *group;

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!(group = calloc(1, sizeof(*group)))) return E_OUTOFMEMORY;
    group->IDCompositionEffectGroup_iface.lpVtbl = &effect_group_vtbl;
    group->device = device;
    group->opacity = 1.0f;
    group->ref = 1;
    device_object_addref(device);
    *out = &group->IDCompositionEffectGroup_iface;
    return S_OK;
}

static const IDCompositionVisual2Vtbl visual_vtbl;

static inline struct composition_visual *visual_from_IDCompositionVisual2(IDCompositionVisual2 *iface)
{
    return CONTAINING_RECORD(iface, struct composition_visual, IDCompositionVisual2_iface);
}

static struct composition_visual *visual_from_public(IDCompositionVisual *iface)
{
    if (!iface || iface->lpVtbl != (IDCompositionVisualVtbl *)&visual_vtbl) return NULL;
    return CONTAINING_RECORD((IDCompositionVisual2 *)iface,
            struct composition_visual, IDCompositionVisual2_iface);
}

static ULONG visual_destroy_locked(struct composition_visual *visual)
{
    struct composition_visual *child, *next;
    ULONG destroyed = 1;

    for (child = visual->first_child; child; child = next)
    {
        next = child->next;
        child->parent = NULL;
        child->previous = NULL;
        child->next = NULL;
        if (!--child->graph_refs && !child->ref)
            destroyed += visual_destroy_locked(child);
    }

    if (visual->content) IUnknown_Release(visual->content);
    if (visual->external_surface) IWineDXGICompositionSurface_Release(visual->external_surface);
    if (visual->effect) IDCompositionEffectGroup_Release(visual->effect);
    free(visual);
    return destroyed;
}

static ULONG visual_release_graph_locked(struct composition_visual *visual)
{
    if (!--visual->graph_refs && !visual->ref)
        return visual_destroy_locked(visual);
    return 0;
}

static HRESULT STDMETHODCALLTYPE visual_QueryInterface(IDCompositionVisual2 *iface,
        REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDCompositionVisual)
            || IsEqualIID(iid, &IID_IDCompositionVisual2))
    {
        IDCompositionVisual2_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE visual_AddRef(IDCompositionVisual2 *iface)
{
    return InterlockedIncrement(&visual_from_IDCompositionVisual2(iface)->ref);
}

static ULONG STDMETHODCALLTYPE visual_Release(IDCompositionVisual2 *iface)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    struct composition_device *device = visual->device;
    ULONG destroyed = 0;
    ULONG ref;

    EnterCriticalSection(&device->lock);
    ref = InterlockedDecrement(&visual->ref);
    if (!ref)
        if (!visual->graph_refs) destroyed = visual_destroy_locked(visual);
    LeaveCriticalSection(&device->lock);
    if (destroyed) device_object_release(device, destroyed);
    return ref;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetXAnimation(IDCompositionVisual2 *iface,
        IDCompositionAnimation *animation)
{
    FIXME("iface %p, animation %p, animations are not retained yet.\n", iface, animation);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetX(IDCompositionVisual2 *iface, float offset)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    EnterCriticalSection(&visual->device->lock);
    visual->offset_x = offset;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetYAnimation(IDCompositionVisual2 *iface,
        IDCompositionAnimation *animation)
{
    FIXME("iface %p, animation %p, animations are not retained yet.\n", iface, animation);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetY(IDCompositionVisual2 *iface, float offset)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    EnterCriticalSection(&visual->device->lock);
    visual->offset_y = offset;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransformObject(IDCompositionVisual2 *iface,
        IDCompositionTransform *transform)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (transform) return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->has_transform = FALSE;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransform(IDCompositionVisual2 *iface,
        const D2D_MATRIX_3X2_F *matrix)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (!matrix) return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->transform = *matrix;
    visual->has_transform = TRUE;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransformParent(IDCompositionVisual2 *iface,
        IDCompositionVisual *parent)
{
    FIXME("iface %p, parent %p, transform-parent dependencies are not retained yet.\n", iface, parent);
    return parent ? E_INVALIDARG : S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetEffect(IDCompositionVisual2 *iface,
        IDCompositionEffect *effect)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    IDCompositionEffectGroup *group = NULL, *previous;

    if (effect && FAILED(IDCompositionEffect_QueryInterface(effect,
            &IID_IDCompositionEffectGroup, (void **)&group)))
        return E_INVALIDARG;
    if (group && (group->lpVtbl != &effect_group_vtbl
            || effect_group_from_IDCompositionEffectGroup(group)->device != visual->device))
    {
        IDCompositionEffectGroup_Release(group);
        return E_INVALIDARG;
    }

    EnterCriticalSection(&visual->device->lock);
    previous = visual->effect;
    visual->effect = group;
    LeaveCriticalSection(&visual->device->lock);
    if (previous) IDCompositionEffectGroup_Release(previous);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBitmapInterpolationMode(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_BITMAP_INTERPOLATION_MODE mode)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (mode != DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
            && mode != DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR
            && mode != DCOMPOSITION_BITMAP_INTERPOLATION_MODE_INHERIT)
        return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->interpolation_mode = mode;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBorderMode(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_BORDER_MODE mode)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (mode != DCOMPOSITION_BORDER_MODE_SOFT && mode != DCOMPOSITION_BORDER_MODE_HARD
            && mode != DCOMPOSITION_BORDER_MODE_INHERIT)
        return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->border_mode = mode;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetClipObject(IDCompositionVisual2 *iface,
        IDCompositionClip *clip)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (clip) return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->has_clip = FALSE;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetClip(IDCompositionVisual2 *iface, const D2D_RECT_F *rect)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (!rect) return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->clip = *rect;
    visual->has_clip = TRUE;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetContent(IDCompositionVisual2 *iface, IUnknown *content)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    IWineDXGICompositionSurface *external = NULL, *previous_external;
    IWineDXGICompositionSwapChain *swapchain;
    struct composition_surface *local = NULL;
    IDCompositionSurface *surface;
    IUnknown *previous;

    TRACE("iface %p, content %p.\n", iface, content);

    if (content)
    {
        if (content->lpVtbl == &handle_surface_vtbl)
        {
            external = surface_from_IUnknown(content)->surface;
            IWineDXGICompositionSurface_AddRef(external);
        }
        else if (SUCCEEDED(IUnknown_QueryInterface(content, &IID_IDCompositionSurface, (void **)&surface)))
        {
            if (surface->lpVtbl == &surface_vtbl)
                local = surface_from_IDCompositionSurface(surface);
            IDCompositionSurface_Release(surface);
            if (!local || local->device != visual->device) return E_INVALIDARG;
        }
        else if (SUCCEEDED(IUnknown_QueryInterface(content, &IID_IWineDXGICompositionSwapChain,
                (void **)&swapchain)))
        {
            HRESULT hr = IWineDXGICompositionSwapChain_get_composition_surface(swapchain, &external);

            IWineDXGICompositionSwapChain_Release(swapchain);
            if (FAILED(hr)) return hr;
        }
        else
            return E_INVALIDARG;
        IUnknown_AddRef(content);
    }

    EnterCriticalSection(&visual->device->lock);
    previous = visual->content;
    previous_external = visual->external_surface;
    visual->content = content;
    visual->local_surface = local;
    visual->external_surface = external;
    LeaveCriticalSection(&visual->device->lock);

    if (previous) IUnknown_Release(previous);
    if (previous_external) IWineDXGICompositionSurface_Release(previous_external);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_AddVisual(IDCompositionVisual2 *iface,
        IDCompositionVisual *child_iface, BOOL insert_above, IDCompositionVisual *reference_iface)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    struct composition_visual *child = visual_from_public(child_iface);
    struct composition_visual *reference = visual_from_public(reference_iface);
    struct composition_visual *ancestor;
    HRESULT hr = S_OK;

    if (!child || (reference_iface && !reference)) return E_INVALIDARG;
    if (child->device != visual->device || (reference && reference->device != visual->device))
        return E_INVALIDARG;

    EnterCriticalSection(&visual->device->lock);
    if (child->parent || child->root_target)
        hr = E_INVALIDARG;
    else if (reference && reference->parent != visual)
        hr = E_INVALIDARG;
    else
    {
        for (ancestor = visual; ancestor; ancestor = ancestor->parent)
            if (ancestor == child) break;
        if (ancestor)
            hr = E_INVALIDARG;
    }

    if (SUCCEEDED(hr))
    {
        if (reference)
        {
            if (insert_above)
            {
                child->previous = reference;
                child->next = reference->next;
            }
            else
            {
                child->previous = reference->previous;
                child->next = reference;
            }
        }
        else if (!insert_above)
        {
            /* Below no sibling, which means above all of them. */
            child->previous = visual->last_child;
            child->next = NULL;
        }
        else
        {
            child->previous = NULL;
            child->next = visual->first_child;
        }

        if (child->previous) child->previous->next = child;
        else visual->first_child = child;
        if (child->next) child->next->previous = child;
        else visual->last_child = child;
        child->parent = visual;
        ++child->graph_refs;
    }
    LeaveCriticalSection(&visual->device->lock);
    return hr;
}

static ULONG visual_detach_locked(struct composition_visual *visual, struct composition_visual *child)
{
    if (child->previous) child->previous->next = child->next;
    else visual->first_child = child->next;
    if (child->next) child->next->previous = child->previous;
    else visual->last_child = child->previous;
    child->parent = NULL;
    child->previous = NULL;
    child->next = NULL;
    return visual_release_graph_locked(child);
}

static HRESULT STDMETHODCALLTYPE visual_RemoveVisual(IDCompositionVisual2 *iface,
        IDCompositionVisual *child_iface)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    struct composition_visual *child = visual_from_public(child_iface);
    ULONG destroyed = 0;
    HRESULT hr = S_OK;

    if (!child || child->device != visual->device) return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    if (child->parent != visual) hr = E_INVALIDARG;
    else destroyed = visual_detach_locked(visual, child);
    LeaveCriticalSection(&visual->device->lock);
    if (destroyed) device_object_release(visual->device, destroyed);
    return hr;
}

static HRESULT STDMETHODCALLTYPE visual_RemoveAllVisuals(IDCompositionVisual2 *iface)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);
    struct composition_device *device = visual->device;
    ULONG destroyed = 0;

    EnterCriticalSection(&device->lock);
    while (visual->first_child)
        destroyed += visual_detach_locked(visual, visual->first_child);
    LeaveCriticalSection(&device->lock);
    if (destroyed) device_object_release(device, destroyed);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetCompositeMode(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_COMPOSITE_MODE mode)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (mode != DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER
            && mode != DCOMPOSITION_COMPOSITE_MODE_DESTINATION_INVERT
            && mode != DCOMPOSITION_COMPOSITE_MODE_MIN_BLEND
            && mode != DCOMPOSITION_COMPOSITE_MODE_INHERIT)
        return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->composite_mode = mode;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOpacityMode(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_OPACITY_MODE mode)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (mode != DCOMPOSITION_OPACITY_MODE_LAYER && mode != DCOMPOSITION_OPACITY_MODE_MULTIPLY
            && mode != DCOMPOSITION_OPACITY_MODE_INHERIT)
        return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->opacity_mode = mode;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBackFaceVisibility(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_BACKFACE_VISIBILITY visibility)
{
    struct composition_visual *visual = visual_from_IDCompositionVisual2(iface);

    if (visibility != DCOMPOSITION_BACKFACE_VISIBILITY_VISIBLE
            && visibility != DCOMPOSITION_BACKFACE_VISIBILITY_HIDDEN
            && visibility != DCOMPOSITION_BACKFACE_VISIBILITY_INHERIT)
        return E_INVALIDARG;
    EnterCriticalSection(&visual->device->lock);
    visual->backface_visibility = visibility;
    LeaveCriticalSection(&visual->device->lock);
    return S_OK;
}

static const IDCompositionVisual2Vtbl visual_vtbl =
{
    visual_QueryInterface,
    visual_AddRef,
    visual_Release,
    visual_SetOffsetXAnimation,
    visual_SetOffsetX,
    visual_SetOffsetYAnimation,
    visual_SetOffsetY,
    visual_SetTransformObject,
    visual_SetTransform,
    visual_SetTransformParent,
    visual_SetEffect,
    visual_SetBitmapInterpolationMode,
    visual_SetBorderMode,
    visual_SetClipObject,
    visual_SetClip,
    visual_SetContent,
    visual_AddVisual,
    visual_RemoveVisual,
    visual_RemoveAllVisuals,
    visual_SetCompositeMode,
    visual_SetOpacityMode,
    visual_SetBackFaceVisibility,
};

static HRESULT create_visual(struct composition_device *device, IDCompositionVisual2 **out)
{
    struct composition_visual *visual;

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!(visual = calloc(1, sizeof(*visual)))) return E_OUTOFMEMORY;

    visual->IDCompositionVisual2_iface.lpVtbl = &visual_vtbl;
    visual->device = device;
    visual->transform._11 = 1.0f;
    visual->transform._22 = 1.0f;
    visual->interpolation_mode = DCOMPOSITION_BITMAP_INTERPOLATION_MODE_INHERIT;
    visual->border_mode = DCOMPOSITION_BORDER_MODE_INHERIT;
    visual->composite_mode = DCOMPOSITION_COMPOSITE_MODE_INHERIT;
    visual->opacity_mode = DCOMPOSITION_OPACITY_MODE_INHERIT;
    visual->backface_visibility = DCOMPOSITION_BACKFACE_VISIBILITY_INHERIT;
    visual->ref = 1;
    device_object_addref(device);
    *out = &visual->IDCompositionVisual2_iface;
    return S_OK;
}

static inline struct composition_target *target_from_IDCompositionTarget(IDCompositionTarget *iface)
{
    return CONTAINING_RECORD(iface, struct composition_target, IDCompositionTarget_iface);
}

static HRESULT STDMETHODCALLTYPE target_QueryInterface(IDCompositionTarget *iface,
        REFIID iid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDCompositionTarget))
    {
        IDCompositionTarget_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE target_AddRef(IDCompositionTarget *iface)
{
    return InterlockedIncrement(&target_from_IDCompositionTarget(iface)->ref);
}

static ULONG STDMETHODCALLTYPE target_Release(IDCompositionTarget *iface)
{
    struct composition_target *target = target_from_IDCompositionTarget(iface);
    struct composition_device *device = target->device;
    ULONG destroyed = 0;
    ULONG ref = InterlockedDecrement(&target->ref);

    if (ref) return ref;
    EnterCriticalSection(&device->lock);
    list_remove(&target->entry);
    if (target->root)
    {
        target->root->root_target = NULL;
        destroyed = visual_release_graph_locked(target->root);
        target->root = NULL;
    }
    LeaveCriticalSection(&device->lock);

    compositor_remove_layer(target->layer);
    free(target);
    device_object_release(device, destroyed + 1);
    return 0;
}

static HRESULT STDMETHODCALLTYPE target_SetRoot(IDCompositionTarget *iface,
        IDCompositionVisual *root_iface)
{
    struct composition_target *target = target_from_IDCompositionTarget(iface);
    struct composition_visual *root = visual_from_public(root_iface);
    struct composition_visual *previous;
    ULONG destroyed = 0;

    if (root_iface && (!root || root->device != target->device)) return E_INVALIDARG;
    EnterCriticalSection(&target->device->lock);
    if (root && root != target->root && (root->parent || root->root_target))
    {
        LeaveCriticalSection(&target->device->lock);
        return E_INVALIDARG;
    }
    if (root == target->root)
    {
        LeaveCriticalSection(&target->device->lock);
        return S_OK;
    }

    previous = target->root;
    target->root = root;
    if (root)
    {
        root->root_target = target;
        ++root->graph_refs;
    }
    if (previous)
    {
        previous->root_target = NULL;
        destroyed = visual_release_graph_locked(previous);
    }
    LeaveCriticalSection(&target->device->lock);
    if (destroyed) device_object_release(target->device, destroyed);
    return S_OK;
}

static const IDCompositionTargetVtbl target_vtbl =
{
    target_QueryInterface,
    target_AddRef,
    target_Release,
    target_SetRoot,
};

static HRESULT create_target(struct composition_device *device, HWND hwnd, BOOL topmost,
        IDCompositionTarget **out)
{
    struct composition_target *target;
    DWORD process_id = 0;
    HRESULT hr;

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!hwnd || hwnd == GetDesktopWindow() || !IsWindow(hwnd)) return E_INVALIDARG;
    GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id != GetCurrentProcessId()) return E_ACCESSDENIED;
    if (!(target = calloc(1, sizeof(*target)))) return E_OUTOFMEMORY;

    target->IDCompositionTarget_iface.lpVtbl = &target_vtbl;
    target->device = device;
    target->ref = 1;
    if (FAILED(hr = compositor_add_layer(hwnd, topmost, &target->layer)))
    {
        free(target);
        return hr;
    }
    EnterCriticalSection(&device->lock);
    list_add_tail(&device->targets, &target->entry);
    LeaveCriticalSection(&device->lock);
    device_object_addref(device);
    *out = &target->IDCompositionTarget_iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_QueryInterface(IDCompositionDevice *iface, REFIID iid, void **out)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);

    if (!out) return E_POINTER;
    *out = NULL;

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDCompositionDevice))
        *out = &device->IDCompositionDevice_iface;
    else if (IsEqualIID(iid, &IID_IDCompositionDevice2)
            || IsEqualIID(iid, &IID_IDCompositionDesktopDevice))
        *out = &device->IDCompositionDesktopDevice_iface;
    else
        return E_NOINTERFACE;

    IDCompositionDevice_AddRef(&device->IDCompositionDevice_iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE device_AddRef(IDCompositionDevice *iface)
{
    return InterlockedIncrement(&device_from_IDCompositionDevice(iface)->ref);
}

static ULONG STDMETHODCALLTYPE device_Release(IDCompositionDevice *iface)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);
    ULONG ref = InterlockedDecrement(&device->ref);

    if (!ref) device_object_release(device, 1);
    return ref;
}

/* Copy the tree, so that later changes only show with the next Commit(). */
static HRESULT build_scene(const struct composition_visual *visual, BOOL linear, struct scene_node **out)
{
    const struct composition_visual *child;
    struct composition_surface *surface;
    struct scene_node *node;
    HRESULT hr = S_OK;
    UINT count = 0;

    for (child = visual->first_child; child; child = child->next) ++count;
    if (!(node = scene_node_create(count))) return E_OUTOFMEMORY;

    if (visual->interpolation_mode != DCOMPOSITION_BITMAP_INTERPOLATION_MODE_INHERIT)
        linear = visual->interpolation_mode == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR;
    if (visual->composite_mode != DCOMPOSITION_COMPOSITE_MODE_INHERIT
            && visual->composite_mode != DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER)
        FIXME("Composite mode %#x is not implemented.\n", visual->composite_mode);

    /* The offset applies before the transform. */
    node->transform = visual->transform;
    node->transform._31 += visual->offset_x * visual->transform._11 + visual->offset_y * visual->transform._21;
    node->transform._32 += visual->offset_x * visual->transform._12 + visual->offset_y * visual->transform._22;
    node->clip = visual->clip;
    node->has_clip = visual->has_clip;
    node->linear = linear;
    node->opacity = visual->effect ? effect_group_from_IDCompositionEffectGroup(visual->effect)->opacity : 1.0f;

    if ((surface = visual->local_surface))
    {
        EnterCriticalSection(&surface->lock);
        if ((node->bitmap = surface->bitmap)) InterlockedIncrement(&surface->bitmap->ref);
        LeaveCriticalSection(&surface->lock);
    }
    if (visual->external_surface)
        hr = scene_node_set_surface(node, visual->external_surface);

    for (child = visual->first_child, count = 0; child && SUCCEEDED(hr); child = child->next)
        hr = build_scene(child, linear, &node->children[count++]);

    if (FAILED(hr))
    {
        scene_node_destroy(node);
        return hr;
    }
    *out = node;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_Commit(IDCompositionDevice *iface)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);
    struct composition_target *target;
    HRESULT hr = S_OK;

    TRACE("iface %p.\n", iface);

    EnterCriticalSection(&device->lock);
    LIST_FOR_EACH_ENTRY(target, &device->targets, struct composition_target, entry)
    {
        target->pending = NULL;
        if (SUCCEEDED(hr) && target->root)
            hr = build_scene(target->root, FALSE, &target->pending);
    }
    LIST_FOR_EACH_ENTRY(target, &device->targets, struct composition_target, entry)
    {
        /* All targets change, or none. */
        if (SUCCEEDED(hr))
            compositor_set_scene(target->layer, target->pending);
        else
            scene_node_destroy(target->pending);
        target->pending = NULL;
    }
    LeaveCriticalSection(&device->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE device_WaitForCommitCompletion(IDCompositionDevice *iface)
{
    TRACE("iface %p.\n", iface);

    compositor_flush();
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_GetFrameStatistics(IDCompositionDevice *iface,
        DCOMPOSITION_FRAME_STATISTICS *statistics)
{
    FIXME("iface %p, statistics %p stub!\n", iface, statistics);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateTargetForHwnd(IDCompositionDevice *iface,
        HWND hwnd, BOOL topmost, IDCompositionTarget **target)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);

    TRACE("iface %p, hwnd %p, topmost %d, target %p.\n", iface, hwnd, topmost, target);
    return create_target(device, hwnd, topmost, target);
}

static HRESULT STDMETHODCALLTYPE device_CreateVisual(IDCompositionDevice *iface,
        IDCompositionVisual **visual)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);
    IDCompositionVisual2 *visual2;
    HRESULT hr;

    if (!visual) return E_INVALIDARG;
    *visual = NULL;
    if (SUCCEEDED(hr = create_visual(device, &visual2)))
        *visual = (IDCompositionVisual *)visual2;
    return hr;
}

static HRESULT STDMETHODCALLTYPE device_CreateSurface(IDCompositionDevice *iface, UINT width,
        UINT height, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode, IDCompositionSurface **surface)
{
    struct composition_device *device = device_from_IDCompositionDevice(iface);

    TRACE("iface %p, size %ux%u, format %#x, alpha %#x, surface %p.\n",
            iface, width, height, format, alpha_mode, surface);
    return create_surface(device, width, height, format, alpha_mode, surface);
}

static HRESULT STDMETHODCALLTYPE device_CreateVirtualSurface(IDCompositionDevice *iface, UINT width,
        UINT height, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode,
        IDCompositionVirtualSurface **surface)
{
    FIXME("iface %p, size %ux%u, format %#x, alpha %#x, surface %p, stub!\n",
            iface, width, height, format, alpha_mode, surface);
    if (surface) *surface = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateSurfaceFromHandle(IDCompositionDevice *iface,
        HANDLE handle, IUnknown **surface)
{
    TRACE("iface %p, handle %p, surface %p.\n", iface, handle, surface);
    return create_handle_surface(device_from_IDCompositionDevice(iface), handle, surface);
}

static HRESULT STDMETHODCALLTYPE device_CreateSurfaceFromHwnd(IDCompositionDevice *iface,
        HWND hwnd, IUnknown **surface)
{
    FIXME("iface %p, hwnd %p, surface %p stub!\n", iface, hwnd, surface);
    if (surface) *surface = NULL;
    return E_NOTIMPL;
}

#define DEVICE_TRANSFORM_STUB(name, type) \
static HRESULT STDMETHODCALLTYPE device_Create##name(IDCompositionDevice *iface, type **out) \
{ \
    FIXME("iface %p, out %p stub!\n", iface, out); \
    if (out) *out = NULL; \
    return E_NOTIMPL; \
}

DEVICE_TRANSFORM_STUB(TranslateTransform, IDCompositionTranslateTransform)
DEVICE_TRANSFORM_STUB(ScaleTransform, IDCompositionScaleTransform)
DEVICE_TRANSFORM_STUB(RotateTransform, IDCompositionRotateTransform)
DEVICE_TRANSFORM_STUB(SkewTransform, IDCompositionSkewTransform)
DEVICE_TRANSFORM_STUB(MatrixTransform, IDCompositionMatrixTransform)
DEVICE_TRANSFORM_STUB(TranslateTransform3D, IDCompositionTranslateTransform3D)
DEVICE_TRANSFORM_STUB(ScaleTransform3D, IDCompositionScaleTransform3D)
DEVICE_TRANSFORM_STUB(RotateTransform3D, IDCompositionRotateTransform3D)
DEVICE_TRANSFORM_STUB(MatrixTransform3D, IDCompositionMatrixTransform3D)
DEVICE_TRANSFORM_STUB(RectangleClip, IDCompositionRectangleClip)
DEVICE_TRANSFORM_STUB(Animation, IDCompositionAnimation)

static HRESULT STDMETHODCALLTYPE device_CreateEffectGroup(IDCompositionDevice *iface,
        IDCompositionEffectGroup **out)
{
    return create_effect_group(device_from_IDCompositionDevice(iface), out);
}

static HRESULT STDMETHODCALLTYPE device_CreateTransformGroup(IDCompositionDevice *iface,
        IDCompositionTransform **transforms, UINT count, IDCompositionTransform **group)
{
    FIXME("iface %p, transforms %p, count %u, group %p stub!\n",
            iface, transforms, count, group);
    if (group) *group = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateTransform3DGroup(IDCompositionDevice *iface,
        IDCompositionTransform3D **transforms, UINT count, IDCompositionTransform3D **group)
{
    FIXME("iface %p, transforms %p, count %u, group %p stub!\n",
            iface, transforms, count, group);
    if (group) *group = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CheckDeviceState(IDCompositionDevice *iface, BOOL *valid)
{
    TRACE("iface %p, valid %p.\n", iface, valid);
    if (!valid) return E_INVALIDARG;
    *valid = TRUE;
    return S_OK;
}

static const IDCompositionDeviceVtbl device_vtbl =
{
    device_QueryInterface,
    device_AddRef,
    device_Release,
    device_Commit,
    device_WaitForCommitCompletion,
    device_GetFrameStatistics,
    device_CreateTargetForHwnd,
    device_CreateVisual,
    device_CreateSurface,
    device_CreateVirtualSurface,
    device_CreateSurfaceFromHandle,
    device_CreateSurfaceFromHwnd,
    device_CreateTranslateTransform,
    device_CreateScaleTransform,
    device_CreateRotateTransform,
    device_CreateSkewTransform,
    device_CreateMatrixTransform,
    device_CreateTransformGroup,
    device_CreateTranslateTransform3D,
    device_CreateScaleTransform3D,
    device_CreateRotateTransform3D,
    device_CreateMatrixTransform3D,
    device_CreateTransform3DGroup,
    device_CreateEffectGroup,
    device_CreateRectangleClip,
    device_CreateAnimation,
    device_CheckDeviceState,
};

static HRESULT STDMETHODCALLTYPE desktop_QueryInterface(IDCompositionDesktopDevice *iface,
        REFIID iid, void **out)
{
    return device_QueryInterface(&device_from_IDCompositionDesktopDevice(iface)->IDCompositionDevice_iface,
            iid, out);
}

static ULONG STDMETHODCALLTYPE desktop_AddRef(IDCompositionDesktopDevice *iface)
{
    return device_AddRef(&device_from_IDCompositionDesktopDevice(iface)->IDCompositionDevice_iface);
}

static ULONG STDMETHODCALLTYPE desktop_Release(IDCompositionDesktopDevice *iface)
{
    return device_Release(&device_from_IDCompositionDesktopDevice(iface)->IDCompositionDevice_iface);
}

static IDCompositionDevice *desktop_device1(IDCompositionDesktopDevice *iface)
{
    return &device_from_IDCompositionDesktopDevice(iface)->IDCompositionDevice_iface;
}

static HRESULT STDMETHODCALLTYPE desktop_Commit(IDCompositionDesktopDevice *iface)
{ return device_Commit(desktop_device1(iface)); }
static HRESULT STDMETHODCALLTYPE desktop_WaitForCommitCompletion(IDCompositionDesktopDevice *iface)
{ return device_WaitForCommitCompletion(desktop_device1(iface)); }
static HRESULT STDMETHODCALLTYPE desktop_GetFrameStatistics(IDCompositionDesktopDevice *iface,
        DCOMPOSITION_FRAME_STATISTICS *statistics)
{ return device_GetFrameStatistics(desktop_device1(iface), statistics); }
static HRESULT STDMETHODCALLTYPE desktop_CreateVisual(IDCompositionDesktopDevice *iface,
        IDCompositionVisual2 **visual)
{
    return create_visual(device_from_IDCompositionDesktopDevice(iface), visual);
}
static HRESULT STDMETHODCALLTYPE desktop_CreateSurfaceFactory(IDCompositionDesktopDevice *iface,
        IUnknown *rendering_device, IDCompositionSurfaceFactory **factory)
{
    FIXME("iface %p, rendering_device %p, factory %p, stub!\n",
            iface, rendering_device, factory);
    if (factory) *factory = NULL;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE desktop_CreateSurface(IDCompositionDesktopDevice *iface, UINT width,
        UINT height, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode, IDCompositionSurface **surface)
{ return device_CreateSurface(desktop_device1(iface), width, height, format, alpha_mode, surface); }
static HRESULT STDMETHODCALLTYPE desktop_CreateVirtualSurface(IDCompositionDesktopDevice *iface,
        UINT width, UINT height, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode,
        IDCompositionVirtualSurface **surface)
{ return device_CreateVirtualSurface(desktop_device1(iface), width, height, format, alpha_mode, surface); }

#define DESKTOP_TRANSFORM_FORWARD(name, type) \
static HRESULT STDMETHODCALLTYPE desktop_Create##name(IDCompositionDesktopDevice *iface, type **out) \
{ return device_Create##name(desktop_device1(iface), out); }

DESKTOP_TRANSFORM_FORWARD(TranslateTransform, IDCompositionTranslateTransform)
DESKTOP_TRANSFORM_FORWARD(ScaleTransform, IDCompositionScaleTransform)
DESKTOP_TRANSFORM_FORWARD(RotateTransform, IDCompositionRotateTransform)
DESKTOP_TRANSFORM_FORWARD(SkewTransform, IDCompositionSkewTransform)
DESKTOP_TRANSFORM_FORWARD(MatrixTransform, IDCompositionMatrixTransform)
DESKTOP_TRANSFORM_FORWARD(TranslateTransform3D, IDCompositionTranslateTransform3D)
DESKTOP_TRANSFORM_FORWARD(ScaleTransform3D, IDCompositionScaleTransform3D)
DESKTOP_TRANSFORM_FORWARD(RotateTransform3D, IDCompositionRotateTransform3D)
DESKTOP_TRANSFORM_FORWARD(MatrixTransform3D, IDCompositionMatrixTransform3D)
DESKTOP_TRANSFORM_FORWARD(EffectGroup, IDCompositionEffectGroup)
DESKTOP_TRANSFORM_FORWARD(RectangleClip, IDCompositionRectangleClip)
DESKTOP_TRANSFORM_FORWARD(Animation, IDCompositionAnimation)

static HRESULT STDMETHODCALLTYPE desktop_CreateTransformGroup(IDCompositionDesktopDevice *iface,
        IDCompositionTransform **transforms, UINT count, IDCompositionTransform **group)
{ return device_CreateTransformGroup(desktop_device1(iface), transforms, count, group); }
static HRESULT STDMETHODCALLTYPE desktop_CreateTransform3DGroup(IDCompositionDesktopDevice *iface,
        IDCompositionTransform3D **transforms, UINT count, IDCompositionTransform3D **group)
{ return device_CreateTransform3DGroup(desktop_device1(iface), transforms, count, group); }
static HRESULT STDMETHODCALLTYPE desktop_CreateTargetForHwnd(IDCompositionDesktopDevice *iface,
        HWND hwnd, BOOL topmost, IDCompositionTarget **target)
{ return device_CreateTargetForHwnd(desktop_device1(iface), hwnd, topmost, target); }
static HRESULT STDMETHODCALLTYPE desktop_CreateSurfaceFromHandle(IDCompositionDesktopDevice *iface,
        HANDLE handle, IUnknown **surface)
{ return device_CreateSurfaceFromHandle(desktop_device1(iface), handle, surface); }
static HRESULT STDMETHODCALLTYPE desktop_CreateSurfaceFromHwnd(IDCompositionDesktopDevice *iface,
        HWND hwnd, IUnknown **surface)
{ return device_CreateSurfaceFromHwnd(desktop_device1(iface), hwnd, surface); }

static const IDCompositionDesktopDeviceVtbl desktop_vtbl =
{
    desktop_QueryInterface,
    desktop_AddRef,
    desktop_Release,
    desktop_Commit,
    desktop_WaitForCommitCompletion,
    desktop_GetFrameStatistics,
    desktop_CreateVisual,
    desktop_CreateSurfaceFactory,
    desktop_CreateSurface,
    desktop_CreateVirtualSurface,
    desktop_CreateTranslateTransform,
    desktop_CreateScaleTransform,
    desktop_CreateRotateTransform,
    desktop_CreateSkewTransform,
    desktop_CreateMatrixTransform,
    desktop_CreateTransformGroup,
    desktop_CreateTranslateTransform3D,
    desktop_CreateScaleTransform3D,
    desktop_CreateRotateTransform3D,
    desktop_CreateMatrixTransform3D,
    desktop_CreateTransform3DGroup,
    desktop_CreateEffectGroup,
    desktop_CreateRectangleClip,
    desktop_CreateAnimation,
    desktop_CreateTargetForHwnd,
    desktop_CreateSurfaceFromHandle,
    desktop_CreateSurfaceFromHwnd,
};

static HRESULT create_device2(IUnknown *rendering_device, REFIID iid, void **out)
{
    struct composition_device *device;
    HRESULT hr;

    if (!out) return E_INVALIDARG;
    *out = NULL;

    if (!IsEqualIID(iid, &IID_IDCompositionDevice)
            && !IsEqualIID(iid, &IID_IDCompositionDesktopDevice))
        return E_NOINTERFACE;

    if (!(device = calloc(1, sizeof(*device)))) return E_OUTOFMEMORY;
    device->IDCompositionDevice_iface.lpVtbl = &device_vtbl;
    device->IDCompositionDesktopDevice_iface.lpVtbl = &desktop_vtbl;
    device->rendering_device = rendering_device;
    if (rendering_device) IUnknown_AddRef(rendering_device);
    InitializeCriticalSection(&device->lock);
    list_init(&device->targets);
    device->ref = 1;
    device->object_refs = 1;

    hr = device_QueryInterface(&device->IDCompositionDevice_iface, iid, out);
    device_Release(&device->IDCompositionDevice_iface);
    return hr;
}

HRESULT WINAPI DCompositionCreateDevice(IDXGIDevice *dxgi_device, REFIID iid, void **device)
{
    TRACE("%p, %s, %p.\n", dxgi_device, debugstr_guid(iid), device);
    return create_device2((IUnknown *)dxgi_device, iid, device);
}

HRESULT WINAPI DCompositionCreateDevice2(IUnknown *rendering_device, REFIID iid, void **device)
{
    TRACE("%p, %s, %p.\n", rendering_device, debugstr_guid(iid), device);

    return create_device2(rendering_device, iid, device);
}

HRESULT WINAPI DCompositionCreateDevice3(IUnknown *rendering_device, REFIID iid, void **device)
{
    TRACE("%p, %s, %p.\n", rendering_device, debugstr_guid(iid), device);

    return create_device2(rendering_device, iid, device);
}

HRESULT WINAPI DCompositionCreateSurfaceHandle(DWORD access, SECURITY_ATTRIBUTES *security_attributes,
        HANDLE *surface_handle)
{
    struct wine_composition_surface_header *header;
    DWORD section_access = SECTION_QUERY;
    HRESULT hr = S_OK;
    HANDLE section;

    TRACE("access %#lx, security_attributes %p, surface_handle %p.\n",
            access, security_attributes, surface_handle);

    if (!surface_handle) return E_INVALIDARG;
    *surface_handle = NULL;

    /* dxgi finds the surface by the id in the section. The section only gives it the
     * lifetime, the access rights and the inheritance of a kernel object. */
    if (!(section = CreateFileMappingW(INVALID_HANDLE_VALUE, security_attributes, PAGE_READWRITE,
            0, sizeof(*header), NULL)))
        return HRESULT_FROM_WIN32(GetLastError());
    if ((header = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(*header))))
    {
        header->magic = WINE_COMPOSITION_SURFACE_MAGIC;
        header->process_id = GetCurrentProcessId();
        if (!AllocateLocallyUniqueId(&header->id)) hr = HRESULT_FROM_WIN32(GetLastError());
        UnmapViewOfFile(header);
    }
    else
        hr = HRESULT_FROM_WIN32(GetLastError());

    if (access & COMPOSITIONOBJECT_READ) section_access |= SECTION_MAP_READ;
    if (access & COMPOSITIONOBJECT_WRITE) section_access |= SECTION_MAP_WRITE;
    if (SUCCEEDED(hr) && !DuplicateHandle(GetCurrentProcess(), section, GetCurrentProcess(), surface_handle,
            section_access, security_attributes && security_attributes->bInheritHandle, 0))
        hr = HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(section);
    return hr;
}
