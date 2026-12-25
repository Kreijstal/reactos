/*
 * DirectComposition private definitions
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

#ifndef __DCOMP_PRIVATE_H
#define __DCOMP_PRIVATE_H

#include <stdarg.h>
#include <stdlib.h>
#include <math.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "objidl.h"
#include "d3d11.h"
#include "dcomp.h"
#include "wine/list.h"
#include "wine/debug.h"

struct wined3d_resource;
struct wined3d_texture;
#include "wine/winedxgi.h"

/* Immutable while more than one reference exists. Top-down premultiplied BGRA. */
struct composition_bitmap
{
    LONG ref;
    UINT width;
    UINT height;
    BOOL opaque;
    DWORD pixels[1];
};

/* A copy of a visual, taken by Commit(). */
struct scene_node
{
    D2D_MATRIX_3X2_F transform;
    D2D_RECT_F clip;
    BOOL has_clip;
    BOOL linear;
    float opacity;
    struct composition_bitmap *bitmap;
    IWineDXGICompositionSurface *surface;
    UINT child_count;
    struct scene_node **children;
};

struct composition_layer;

struct composition_bitmap *composition_bitmap_create(UINT width, UINT height, BOOL opaque);
void composition_bitmap_release(struct composition_bitmap *bitmap);

struct scene_node *scene_node_create(UINT child_count);
HRESULT scene_node_set_surface(struct scene_node *node, IWineDXGICompositionSurface *surface);
void scene_node_destroy(struct scene_node *node);

HRESULT compositor_add_layer(HWND hwnd, BOOL topmost, struct composition_layer **layer);
void compositor_remove_layer(struct composition_layer *layer);
void compositor_set_scene(struct composition_layer *layer, struct scene_node *scene);
void compositor_flush(void);

#endif
