/*
 * Software compositor for DirectComposition
 *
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

#include "dcomp_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(dcomp);

/* On Windows, DWM composes the visuals with the content of the window. Without
 * DWM, a thread of the process does it, and draws the result to the window.
 * The target windows are subclassed to draw again when a part gets exposed. */

struct dib
{
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    DWORD *bits;
    int width;
    int height;
};

struct composed_window
{
    struct list entry;
    HWND hwnd;
    WNDPROC proc;
    BOOL unicode;
    struct composition_layer *layers[2];    /* Indexed by topmost */
    struct dib backdrop;                    /* What the window itself has drawn */
    struct dib output;
};

struct composition_layer
{
    struct composed_window *window;         /* NULL once the window is destroyed */
    BOOL topmost;
    struct scene_node *scene;
    BOOL has_surfaces;                      /* The scene can change without a commit */
    BOOL dirty;
    BOOL opaque;
    struct dib image;
};

struct clip
{
    const struct clip *next;
    D2D_RECT_F rect;
    D2D_MATRIX_3X2_F inverse;
};

struct canvas
{
    DWORD *bits;
    int width;
    int height;
};

static struct list composed_windows = LIST_INIT(composed_windows);
static HANDLE compositor_event;

/* Protects all of the above. Never held while calling a window procedure. */
static CRITICAL_SECTION compositor_cs;
static CRITICAL_SECTION_DEBUG compositor_cs_debug =
{
    0, 0, &compositor_cs,
    {&compositor_cs_debug.ProcessLocksList, &compositor_cs_debug.ProcessLocksList},
    0, 0, {(DWORD_PTR)(__FILE__ ": compositor_cs")}
};
static CRITICAL_SECTION compositor_cs = {&compositor_cs_debug, -1, 0, 0, 0, 0};

struct composition_bitmap *composition_bitmap_create(UINT width, UINT height, BOOL opaque)
{
    struct composition_bitmap *bitmap;

    if (height > (~(SIZE_T)0 - sizeof(*bitmap)) / sizeof(*bitmap->pixels) / width)
        return NULL;
    if (!(bitmap = calloc(1, FIELD_OFFSET(struct composition_bitmap, pixels)
            + (SIZE_T)width * height * sizeof(*bitmap->pixels))))
        return NULL;
    bitmap->ref = 1;
    bitmap->width = width;
    bitmap->height = height;
    bitmap->opaque = opaque;
    return bitmap;
}

void composition_bitmap_release(struct composition_bitmap *bitmap)
{
    if (!InterlockedDecrement(&bitmap->ref))
        free(bitmap);
}

struct scene_node *scene_node_create(UINT child_count)
{
    struct scene_node *node;

    if (!(node = calloc(1, sizeof(*node))))
        return NULL;
    if (child_count && !(node->children = calloc(child_count, sizeof(*node->children))))
    {
        free(node);
        return NULL;
    }
    node->child_count = child_count;
    return node;
}

/* Only after compositor_add_layer(), which creates the event. */
HRESULT scene_node_set_surface(struct scene_node *node, IWineDXGICompositionSurface *surface)
{
    HRESULT hr;

    if (FAILED(hr = IWineDXGICompositionSurface_subscribe(surface, compositor_event)))
        return hr;
    IWineDXGICompositionSurface_AddRef(node->surface = surface);
    return S_OK;
}

void scene_node_destroy(struct scene_node *node)
{
    UINT i;

    if (!node)
        return;
    for (i = 0; i < node->child_count; ++i)
        scene_node_destroy(node->children[i]);
    free(node->children);
    if (node->bitmap)
        composition_bitmap_release(node->bitmap);
    if (node->surface)
    {
        IWineDXGICompositionSurface_unsubscribe(node->surface, compositor_event);
        IWineDXGICompositionSurface_Release(node->surface);
    }
    free(node);
}

static BOOL scene_node_has_surfaces(const struct scene_node *node)
{
    UINT i;

    if (node->surface)
        return TRUE;
    for (i = 0; i < node->child_count; ++i)
    {
        if (scene_node_has_surfaces(node->children[i]))
            return TRUE;
    }
    return FALSE;
}

static void dib_destroy(struct dib *dib)
{
    if (dib->dc)
    {
        SelectObject(dib->dc, dib->previous);
        DeleteObject(dib->bitmap);
        DeleteDC(dib->dc);
    }
    memset(dib, 0, sizeof(*dib));
}

static BOOL dib_create(struct dib *dib, int width, int height)
{
    BITMAPINFO info;
    void *bits;

    memset(dib, 0, sizeof(*dib));
    memset(&info, 0, sizeof(info));
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    if (!(dib->dc = CreateCompatibleDC(NULL)))
        return FALSE;
    if (!(dib->bitmap = CreateDIBSection(dib->dc, &info, DIB_RGB_COLORS, &bits, NULL, 0)))
    {
        DeleteDC(dib->dc);
        dib->dc = NULL;
        return FALSE;
    }
    dib->previous = SelectObject(dib->dc, dib->bitmap);
    dib->bits = bits;
    dib->width = width;
    dib->height = height;
    return TRUE;
}

static BOOL dib_resize(struct dib *dib, int width, int height)
{
    if (dib->dc && dib->width == width && dib->height == height)
        return TRUE;
    dib_destroy(dib);
    return dib_create(dib, width, height);
}

/* c * a / 255 for each of the channels */
static inline DWORD scale_pixel(DWORD c, DWORD a)
{
    DWORD rb = (c & 0x00ff00ff) * a + 0x00800080;
    DWORD ag = ((c >> 8) & 0x00ff00ff) * a + 0x00800080;

    rb = ((rb + ((rb >> 8) & 0x00ff00ff)) >> 8) & 0x00ff00ff;
    ag = (ag + ((ag >> 8) & 0x00ff00ff)) & 0xff00ff00;
    return rb | ag;
}

static void blend_row(DWORD *dst, const DWORD *src, int count)
{
    DWORD alpha;
    int i;

    for (i = 0; i < count; ++i)
    {
        alpha = src[i] >> 24;
        if (alpha == 0xff)
            dst[i] = src[i];
        else if (src[i])
            dst[i] = src[i] + scale_pixel(dst[i], 0xff - alpha);
    }
}

/* The result applies a before b. */
static D2D_MATRIX_3X2_F multiply(const D2D_MATRIX_3X2_F *a, const D2D_MATRIX_3X2_F *b)
{
    D2D_MATRIX_3X2_F m;

    m._11 = a->_11 * b->_11 + a->_12 * b->_21;
    m._12 = a->_11 * b->_12 + a->_12 * b->_22;
    m._21 = a->_21 * b->_11 + a->_22 * b->_21;
    m._22 = a->_21 * b->_12 + a->_22 * b->_22;
    m._31 = a->_31 * b->_11 + a->_32 * b->_21 + b->_31;
    m._32 = a->_31 * b->_12 + a->_32 * b->_22 + b->_32;
    return m;
}

static BOOL invert(D2D_MATRIX_3X2_F *out, const D2D_MATRIX_3X2_F *m)
{
    float d = m->_11 * m->_22 - m->_12 * m->_21;

    /* Also false for a NaN */
    if (!(fabsf(d) > 1e-12f))
        return FALSE;
    out->_11 = m->_22 / d;
    out->_12 = -m->_12 / d;
    out->_21 = -m->_21 / d;
    out->_22 = m->_11 / d;
    out->_31 = -(m->_31 * out->_11 + m->_32 * out->_21);
    out->_32 = -(m->_31 * out->_12 + m->_32 * out->_22);
    return TRUE;
}

static int first_pixel(float edge)
{
    /* A pixel belongs to an area if its center does. */
    if (!(edge > -1e6f))
        return -1000000;
    if (edge > 1e6f)
        return 1000000;
    return (int)ceilf(edge - 0.5f);
}

static void intersect_bounds(RECT *bounds, const D2D_RECT_F *rect, const D2D_MATRIX_3X2_F *m)
{
    float x[4], y[4], left, top, right, bottom;
    RECT r;
    int i;

    x[0] = rect->left * m->_11 + rect->top * m->_21;
    y[0] = rect->left * m->_12 + rect->top * m->_22;
    x[1] = rect->right * m->_11 + rect->top * m->_21;
    y[1] = rect->right * m->_12 + rect->top * m->_22;
    x[2] = rect->left * m->_11 + rect->bottom * m->_21;
    y[2] = rect->left * m->_12 + rect->bottom * m->_22;
    x[3] = rect->right * m->_11 + rect->bottom * m->_21;
    y[3] = rect->right * m->_12 + rect->bottom * m->_22;

    left = right = x[0];
    top = bottom = y[0];
    for (i = 1; i < 4; ++i)
    {
        left = min(left, x[i]);
        right = max(right, x[i]);
        top = min(top, y[i]);
        bottom = max(bottom, y[i]);
    }
    SetRect(&r, first_pixel(left + m->_31), first_pixel(top + m->_32),
            first_pixel(right + m->_31), first_pixel(bottom + m->_32));
    if (rect->left >= rect->right || rect->top >= rect->bottom || !IntersectRect(bounds, bounds, &r))
        SetRectEmpty(bounds);
}

static inline DWORD sample_pixel(const DWORD *pixels, UINT pitch, int width, int height, int x, int y)
{
    x = max(0, min(x, width - 1));
    y = max(0, min(y, height - 1));
    return ((const DWORD *)((const BYTE *)pixels + (SIZE_T)y * pitch))[x];
}

static DWORD sample_linear(const DWORD *pixels, UINT pitch, int width, int height, float x, float y)
{
    int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f), i;
    DWORD fx = (DWORD)((x - 0.5f - x0) * 256.0f), fy = (DWORD)((y - 0.5f - y0) * 256.0f);
    DWORD c[4], result = 0, value;

    c[0] = sample_pixel(pixels, pitch, width, height, x0, y0);
    c[1] = sample_pixel(pixels, pitch, width, height, x0 + 1, y0);
    c[2] = sample_pixel(pixels, pitch, width, height, x0, y0 + 1);
    c[3] = sample_pixel(pixels, pitch, width, height, x0 + 1, y0 + 1);
    for (i = 0; i < 32; i += 8)
    {
        value = (((c[0] >> i) & 0xff) * (256 - fx) + ((c[1] >> i) & 0xff) * fx) * (256 - fy)
                + (((c[2] >> i) & 0xff) * (256 - fx) + ((c[3] >> i) & 0xff) * fx) * fy;
        result |= ((value + 0x8000) >> 16) << i;
    }
    return result;
}

static void draw_pixels(const struct canvas *canvas, const DWORD *pixels, UINT width, UINT height, UINT pitch,
        BOOL opaque, const D2D_MATRIX_3X2_F *m, const struct clip *clips, RECT bounds, BOOL linear)
{
    const D2D_RECT_F content = {0.0f, 0.0f, (float)width, (float)height};
    const struct clip *clip;
    D2D_MATRIX_3X2_F inverse;
    float px, py, u, v;
    const DWORD *src;
    DWORD *dst, c;
    int x, y, dx, dy;

    intersect_bounds(&bounds, &content, m);
    if (IsRectEmpty(&bounds) || !invert(&inverse, m))
        return;

    if (!clips && m->_11 == 1.0f && m->_22 == 1.0f && m->_12 == 0.0f && m->_21 == 0.0f
            && (!linear || (floorf(m->_31) == m->_31 && floorf(m->_32) == m->_32)))
    {
        dx = first_pixel(m->_31);
        dy = first_pixel(m->_32);
        for (y = bounds.top; y < bounds.bottom; ++y)
        {
            src = (const DWORD *)((const BYTE *)pixels + (SIZE_T)(y - dy) * pitch) + bounds.left - dx;
            dst = canvas->bits + (SIZE_T)y * canvas->width + bounds.left;
            if (opaque)
                memcpy(dst, src, (bounds.right - bounds.left) * sizeof(*dst));
            else
                blend_row(dst, src, bounds.right - bounds.left);
        }
        return;
    }

    for (y = bounds.top; y < bounds.bottom; ++y)
    {
        dst = canvas->bits + (SIZE_T)y * canvas->width;
        py = y + 0.5f;
        for (x = bounds.left; x < bounds.right; ++x)
        {
            px = x + 0.5f;
            for (clip = clips; clip; clip = clip->next)
            {
                u = px * clip->inverse._11 + py * clip->inverse._21 + clip->inverse._31;
                v = px * clip->inverse._12 + py * clip->inverse._22 + clip->inverse._32;
                if (u < clip->rect.left || u >= clip->rect.right || v < clip->rect.top || v >= clip->rect.bottom)
                    break;
            }
            if (clip)
                continue;
            u = px * inverse._11 + py * inverse._21 + inverse._31;
            v = px * inverse._12 + py * inverse._22 + inverse._32;
            if (u < 0.0f || v < 0.0f || u >= width || v >= height)
                continue;
            if (linear)
                c = sample_linear(pixels, pitch, width, height, u, v);
            else
                c = sample_pixel(pixels, pitch, width, height, (int)u, (int)v);
            blend_row(&dst[x], &c, 1);
        }
    }
}

static void draw_node(const struct canvas *canvas, const struct scene_node *node, const D2D_MATRIX_3X2_F *parent,
        const struct clip *clips, RECT bounds)
{
    struct wine_composition_frame frame;
    D2D_MATRIX_3X2_F transform, m;
    struct canvas group;
    struct clip clip;
    DWORD opacity;
    DWORD *row;
    UINT i;
    int x, y;

    transform = multiply(&node->transform, parent);

    if (node->has_clip)
    {
        intersect_bounds(&bounds, &node->clip, &transform);
        if ((transform._12 != 0.0f || transform._21 != 0.0f) && (transform._11 != 0.0f || transform._22 != 0.0f))
        {
            if (!invert(&clip.inverse, &transform))
                return;
            clip.rect = node->clip;
            clip.next = clips;
            clips = &clip;
        }
    }

    opacity = (DWORD)(node->opacity * 255.0f + 0.5f);
    if (IsRectEmpty(&bounds) || !opacity)
        return;

    /* The opacity applies to the subtree as a whole. */
    group = *canvas;
    if (opacity < 0xff && !(group.bits = calloc((SIZE_T)canvas->width * canvas->height, sizeof(*group.bits))))
        return;

    if (node->bitmap)
        draw_pixels(&group, node->bitmap->pixels, node->bitmap->width, node->bitmap->height,
                node->bitmap->width * sizeof(*node->bitmap->pixels), node->bitmap->opaque,
                &transform, clips, bounds, node->linear);
    if (node->surface)
    {
        if (IWineDXGICompositionSurface_map(node->surface, &frame) == S_OK)
        {
            m._11 = frame.transform._11;
            m._12 = frame.transform._12;
            m._21 = frame.transform._21;
            m._22 = frame.transform._22;
            m._31 = frame.transform._31;
            m._32 = frame.transform._32;
            m = multiply(&m, &transform);
            draw_pixels(&group, frame.pixels, frame.width, frame.height, frame.pitch, frame.opaque,
                    &m, clips, bounds, node->linear);
        }
        IWineDXGICompositionSurface_unmap(node->surface);
    }
    for (i = 0; i < node->child_count; ++i)
        draw_node(&group, node->children[i], &transform, clips, bounds);

    if (group.bits == canvas->bits)
        return;
    for (y = bounds.top; y < bounds.bottom; ++y)
    {
        row = group.bits + (SIZE_T)y * group.width;
        for (x = bounds.left; x < bounds.right; ++x)
            row[x] = scale_pixel(row[x], opacity);
        blend_row(canvas->bits + (SIZE_T)y * canvas->width + bounds.left, row + bounds.left,
                bounds.right - bounds.left);
    }
    free(group.bits);
}

static BOOL layer_compose(struct composition_layer *layer, int width, int height)
{
    static const D2D_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    struct canvas canvas;
    SIZE_T i, count;
    RECT bounds;

    if (!dib_resize(&layer->image, width, height))
        return FALSE;
    GdiFlush();

    canvas.bits = layer->image.bits;
    canvas.width = width;
    canvas.height = height;
    count = (SIZE_T)width * height;
    memset(canvas.bits, 0, count * sizeof(*canvas.bits));
    SetRect(&bounds, 0, 0, width, height);
    draw_node(&canvas, layer->scene, &identity, NULL, bounds);

    for (i = 0; i < count && canvas.bits[i] >> 24 == 0xff; ++i);
    layer->opaque = i == count;
    layer->dirty = FALSE;
    return TRUE;
}

static struct composed_window *find_window(HWND hwnd)
{
    struct composed_window *window;

    LIST_FOR_EACH_ENTRY(window, &composed_windows, struct composed_window, entry)
    {
        if (window->hwnd == hwnd)
            return window;
    }
    return NULL;
}

static HDC window_get_dc(const struct composed_window *window, BOOL over_children)
{
    HDC dc = GetDCEx(window->hwnd, 0, DCX_CACHE | DCX_CLIPSIBLINGS | (over_children ? 0 : DCX_CLIPCHILDREN));

    if (dc)
        SetLayout(dc, 0);
    return dc;
}

static BOOL window_needs_backdrop(const struct composed_window *window)
{
    const struct composition_layer *normal = window->layers[0], *topmost = window->layers[1];

    if (topmost && topmost->scene && topmost->opaque)
        return FALSE;
    if (topmost && topmost->scene)
        return TRUE;
    return normal && normal->scene && !normal->opaque;
}

/* Take the pixels that the window has drawn in the region, or in all of its client area. */
static BOOL window_capture_backdrop(struct composed_window *window, HRGN region, int width, int height)
{
    struct dib *backdrop = &window->backdrop, resized;
    SIZE_T i;
    HDC dc;

    if (!backdrop->dc)
        region = NULL;
    if (!backdrop->dc || backdrop->width != width || backdrop->height != height)
    {
        if (!dib_create(&resized, width, height))
            return FALSE;
        if (backdrop->dc)
            BitBlt(resized.dc, 0, 0, backdrop->width, backdrop->height, backdrop->dc, 0, 0, SRCCOPY);
        dib_destroy(backdrop);
        *backdrop = resized;
    }

    if (!(dc = window_get_dc(window, FALSE)))
        return FALSE;
    SelectClipRgn(backdrop->dc, region);
    BitBlt(backdrop->dc, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    SelectClipRgn(backdrop->dc, NULL);
    ReleaseDC(window->hwnd, dc);
    GdiFlush();
    for (i = 0; i < (SIZE_T)width * height; ++i)
        backdrop->bits[i] |= 0xff000000;
    return TRUE;
}

static void window_blit(struct composed_window *window)
{
    const struct composition_layer *layer, *topmost = window->layers[1];
    const struct dib *image = NULL;
    BOOL over_children = FALSE;
    int width, height, i, y;
    HDC dc;

    if (topmost && topmost->scene && topmost->opaque && topmost->image.dc)
    {
        image = &topmost->image;
        over_children = TRUE;
    }
    else if (!window_needs_backdrop(window))
    {
        if (window->layers[0] && window->layers[0]->scene && window->layers[0]->image.dc)
            image = &window->layers[0]->image;
    }
    else
    {
        /* Translucent parts of a topmost layer do not cover child windows,
         * whose pixels are not known here. */
        for (i = 0; i < 2 && !image; ++i)
        {
            if (window->layers[i] && window->layers[i]->scene && window->layers[i]->image.dc)
                image = &window->layers[i]->image;
        }
        if (!image)
            return;
        width = image->width;
        height = image->height;
        image = NULL;
        if (window->backdrop.width != width || window->backdrop.height != height)
        {
            if (!window_capture_backdrop(window, NULL, width, height))
                return;
        }
        if (!dib_resize(&window->output, width, height))
            return;
        GdiFlush();
        memcpy(window->output.bits, window->backdrop.bits, (SIZE_T)width * height * sizeof(DWORD));
        for (i = 0; i < 2; ++i)
        {
            layer = window->layers[i];
            if (!layer || !layer->scene || layer->image.width != width || layer->image.height != height)
                continue;
            for (y = 0; y < height; ++y)
                blend_row(window->output.bits + (SIZE_T)y * width, layer->image.bits + (SIZE_T)y * width, width);
        }
        image = &window->output;
    }

    if (!image || !(dc = window_get_dc(window, over_children)))
        return;
    BitBlt(dc, 0, 0, image->width, image->height, image->dc, 0, 0, SRCCOPY);
    ReleaseDC(window->hwnd, dc);
    GdiFlush();
}

/* Compose what has changed. Hidden windows are composed when they get painted. */
static BOOL window_compose(struct composed_window *window)
{
    struct composition_layer *layer;
    BOOL changed = FALSE;
    RECT rect;
    int i;

    if (!IsWindowVisible(window->hwnd) || !GetClientRect(window->hwnd, &rect) || IsRectEmpty(&rect))
        return FALSE;

    for (i = 0; i < 2; ++i)
    {
        if (!(layer = window->layers[i]) || !layer->scene)
            continue;
        if (layer->dirty || layer->image.width != rect.right || layer->image.height != rect.bottom)
            changed |= layer_compose(layer, rect.right, rect.bottom);
    }
    return changed;
}

static void compose_windows(void)
{
    struct composed_window *window;

    LIST_FOR_EACH_ENTRY(window, &composed_windows, struct composed_window, entry)
    {
        if (window_compose(window))
            window_blit(window);
    }
}

void compositor_flush(void)
{
    EnterCriticalSection(&compositor_cs);
    compose_windows();
    LeaveCriticalSection(&compositor_cs);
}

static DWORD WINAPI compositor_thread(void *arg)
{
    struct composed_window *window;
    int i;

    while (!WaitForSingleObject(compositor_event, INFINITE))
    {
        EnterCriticalSection(&compositor_cs);
        LIST_FOR_EACH_ENTRY(window, &composed_windows, struct composed_window, entry)
        {
            for (i = 0; i < 2; ++i)
            {
                if (window->layers[i] && window->layers[i]->has_surfaces)
                    window->layers[i]->dirty = TRUE;
            }
        }
        compose_windows();
        LeaveCriticalSection(&compositor_cs);
        /* Do not draw more often than a display could show. */
        Sleep(10);
    }
    return 0;
}

static void window_destroy(struct composed_window *window)
{
    list_remove(&window->entry);
    dib_destroy(&window->backdrop);
    dib_destroy(&window->output);
    free(window);
}

static LRESULT CALLBACK composed_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    struct composed_window *window;
    HRGN region = NULL;
    BOOL unicode;
    LRESULT ret;
    WNDPROC proc;
    RECT rect;
    HDC dc;
    int i;

    EnterCriticalSection(&compositor_cs);
    if (!(window = find_window(hwnd)))
    {
        LeaveCriticalSection(&compositor_cs);
        return IsWindowUnicode(hwnd) ? DefWindowProcW(hwnd, message, wparam, lparam)
                : DefWindowProcA(hwnd, message, wparam, lparam);
    }
    proc = window->proc;
    unicode = window->unicode;

    if (message == WM_PAINT && (region = CreateRectRgn(0, 0, 0, 0)))
    {
        GetUpdateRgn(hwnd, region, FALSE);
        /* Whatever the window does not draw now must not show the layers already. */
        if (window_needs_backdrop(window) && window->backdrop.dc && (dc = window_get_dc(window, FALSE)))
        {
            SelectClipRgn(dc, region);
            BitBlt(dc, 0, 0, window->backdrop.width, window->backdrop.height, window->backdrop.dc, 0, 0, SRCCOPY);
            ReleaseDC(hwnd, dc);
        }
    }
    LeaveCriticalSection(&compositor_cs);

    if (unicode)
        ret = CallWindowProcW(proc, hwnd, message, wparam, lparam);
    else
        ret = CallWindowProcA(proc, hwnd, message, wparam, lparam);

    if (region)
    {
        EnterCriticalSection(&compositor_cs);
        if ((window = find_window(hwnd)))
        {
            window_compose(window);
            if (window_needs_backdrop(window) && GetClientRect(hwnd, &rect) && !IsRectEmpty(&rect))
                window_capture_backdrop(window, region, rect.right, rect.bottom);
            window_blit(window);
        }
        LeaveCriticalSection(&compositor_cs);
        DeleteObject(region);
    }
    else if (message == WM_NCDESTROY)
    {
        EnterCriticalSection(&compositor_cs);
        if ((window = find_window(hwnd)))
        {
            for (i = 0; i < 2; ++i)
            {
                if (window->layers[i])
                    window->layers[i]->window = NULL;
            }
            window_destroy(window);
        }
        LeaveCriticalSection(&compositor_cs);
    }
    return ret;
}

static HRESULT compositor_start(void)
{
    HMODULE module;
    HANDLE thread;

    if (compositor_event)
        return S_OK;

    /* The thread and the window procedure stay. */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            (const WCHAR *)compositor_thread, &module))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!(compositor_event = CreateEventW(NULL, FALSE, FALSE, NULL)))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!(thread = CreateThread(NULL, 0, compositor_thread, NULL, 0, NULL)))
    {
        HRESULT hr = HRESULT_FROM_WIN32(GetLastError());

        CloseHandle(compositor_event);
        compositor_event = NULL;
        return hr;
    }
    CloseHandle(thread);
    return S_OK;
}

HRESULT compositor_add_layer(HWND hwnd, BOOL topmost, struct composition_layer **out)
{
    struct composition_layer *layer;
    struct composed_window *window;
    HRESULT hr;

    topmost = !!topmost;
    if (!(layer = calloc(1, sizeof(*layer))))
        return E_OUTOFMEMORY;
    layer->topmost = topmost;

    EnterCriticalSection(&compositor_cs);
    if (FAILED(hr = compositor_start()))
        goto done;

    if (!(window = find_window(hwnd)))
    {
        if (!(window = calloc(1, sizeof(*window))))
        {
            hr = E_OUTOFMEMORY;
            goto done;
        }
        window->hwnd = hwnd;
        window->unicode = IsWindowUnicode(hwnd);
        if (window->unicode)
            window->proc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)composed_window_proc);
        else
            window->proc = (WNDPROC)SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)composed_window_proc);
        if (!window->proc)
        {
            hr = HRESULT_FROM_WIN32(GetLastError());
            free(window);
            goto done;
        }
        list_add_tail(&composed_windows, &window->entry);
    }
    if (window->layers[topmost])
    {
        hr = DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED;
        goto done;
    }
    window->layers[topmost] = layer;
    layer->window = window;
    *out = layer;

done:
    LeaveCriticalSection(&compositor_cs);
    if (FAILED(hr))
        free(layer);
    return hr;
}

void compositor_remove_layer(struct composition_layer *layer)
{
    struct composed_window *window;

    EnterCriticalSection(&compositor_cs);
    if ((window = layer->window))
    {
        window->layers[layer->topmost] = NULL;
        if (layer->scene)
            InvalidateRect(window->hwnd, NULL, TRUE);
        /* The window stays subclassed, its thread may be in the window procedure. */
        if (!window->layers[!layer->topmost])
        {
            dib_destroy(&window->backdrop);
            dib_destroy(&window->output);
        }
    }
    LeaveCriticalSection(&compositor_cs);

    scene_node_destroy(layer->scene);
    dib_destroy(&layer->image);
    free(layer);
}

void compositor_set_scene(struct composition_layer *layer, struct scene_node *scene)
{
    struct scene_node *previous;

    EnterCriticalSection(&compositor_cs);
    previous = layer->scene;
    layer->scene = scene;
    layer->has_surfaces = scene && scene_node_has_surfaces(scene);
    layer->dirty = TRUE;
    /* Let the window draw what the layer has covered. */
    if (previous && !scene && layer->window)
        InvalidateRect(layer->window->hwnd, NULL, TRUE);
    LeaveCriticalSection(&compositor_cs);

    SetEvent(compositor_event);
    scene_node_destroy(previous);
}
