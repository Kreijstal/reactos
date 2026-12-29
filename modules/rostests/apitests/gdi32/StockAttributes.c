/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for SetBitmapAttributes, SetBrushAttributes and their opposites
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define SC_BB_STOCKOBJ 1

typedef HGDIOBJ (WINAPI *FN_ATTRIBUTES)(HGDIOBJ, DWORD);

static FN_ATTRIBUTES pSetBitmapAttributes, pClearBitmapAttributes, pSetBrushAttributes, pClearBrushAttributes;

/* The process ends with every one of these objects, which must not hurt the system */
static
VOID
TestObject(HGDIOBJ hObject, FN_ATTRIBUTES pSet, FN_ATTRIBUTES pClear, FN_ATTRIBUTES pSetOther)
{
    DWORD Count = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    HGDIOBJ hStock, hObject2;

    ok(pSetOther(hObject, SC_BB_STOCKOBJ) == NULL, "An object of another type was accepted\n");
    ok(pClear(hObject, SC_BB_STOCKOBJ) == NULL, "The object is not a stock object\n");

    hStock = pSet(hObject, SC_BB_STOCKOBJ);
    ok(hStock != NULL, "Could not make a stock object\n");
    ok(hStock != hObject, "The handle did not change\n");
    ok_long(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), Count - 1);
    ok(pSet(hStock, SC_BB_STOCKOBJ) == NULL, "The object already is a stock object\n");

    /* A stock object can not be deleted */
    DeleteObject(hStock);
    hObject2 = pClear(hStock, SC_BB_STOCKOBJ);
    ok(hObject2 == hObject, "Expected %p, got %p\n", hObject, hObject2);
    ok_long(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS), Count);
    ok(DeleteObject(hObject2), "DeleteObject failed\n");

    hObject2 = pClear(hStock, SC_BB_STOCKOBJ);
    ok(hObject2 == NULL, "The object was deleted\n");
}

START_TEST(StockAttributes)
{
    HMODULE hGdi = GetModuleHandleW(L"gdi32.dll");
    HBRUSH hBrush;

    pSetBitmapAttributes = (FN_ATTRIBUTES)GetProcAddress(hGdi, "SetBitmapAttributes");
    pClearBitmapAttributes = (FN_ATTRIBUTES)GetProcAddress(hGdi, "ClearBitmapAttributes");
    pSetBrushAttributes = (FN_ATTRIBUTES)GetProcAddress(hGdi, "SetBrushAttributes");
    pClearBrushAttributes = (FN_ATTRIBUTES)GetProcAddress(hGdi, "ClearBrushAttributes");
    if (!pSetBitmapAttributes || !pClearBitmapAttributes || !pSetBrushAttributes || !pClearBrushAttributes)
    {
        skip("The functions are not available\n");
        return;
    }

    TestObject(CreateBitmap(8, 8, 1, 1, NULL), pSetBitmapAttributes, pClearBitmapAttributes, pSetBrushAttributes);
    TestObject(CreateSolidBrush(RGB(1, 2, 3)), pSetBrushAttributes, pClearBrushAttributes, pSetBitmapAttributes);

    /* Nobody can take the stock objects of the system */
    hBrush = GetStockObject(WHITE_BRUSH);
    ok(pClearBrushAttributes(hBrush, SC_BB_STOCKOBJ) == NULL, "Took the white brush\n");
    ok(GetStockObject(WHITE_BRUSH) == hBrush, "The white brush changed\n");
    ok(GetObjectType(hBrush) == OBJ_BRUSH, "The white brush is gone\n");
}
