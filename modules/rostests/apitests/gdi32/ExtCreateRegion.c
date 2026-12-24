/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPL - See COPYING in the top level directory
 * PURPOSE:         Test for ExtCeateRegion
 * PROGRAMMERS:     Timo Kreuzer
 */

#include "precomp.h"

#include <math.h>

VOID
InitXFORM(
    PXFORM pxform,
    FLOAT eM11,
    FLOAT eM12,
    FLOAT eM21,
    FLOAT eM22,
    FLOAT eDx,
    FLOAT eDy)
{
    pxform->eM11 = eM11;
    pxform->eM12 = eM12;
    pxform->eM21 = eM21;
    pxform->eM22 = eM22;
    pxform->eDx = eDx;
    pxform->eDy = eDy;
}

#if 0
void Test_ExtCreateRegion_Parameters()
{
    hrgn = ExtCreateRegion(NULL, 1, pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed\n");
}
#endif // 0

#define CheckRect(prect, _left, _top, _right, _bottom) \
do { \
    ok(((prect)->left == _left) && ((prect)->top == _top) && \
       ((prect)->right == _right) && ((prect)->bottom == _bottom), \
       "Region does not match, expected (%d,%d,%d,%d) got (%ld,%ld,%ld,%ld)\n", \
       _left, _top, _right, _bottom, \
       (prect)->left, (prect)->top, (prect)->right, (prect)->bottom); \
} while (0)

#define CheckRectRegion(hrgn, _left, _top, _right, _bottom) \
do { \
    HRGN hrgnTemp = CreateRectRgn(_left, _top, _right, _bottom); \
    RECT rcTemp; \
    ok(GetRgnBox(hrgn, &rcTemp) == SIMPLEREGION, "Region is not SIMPLEREGION\n"); \
    CheckRect(&rcTemp, _left, _top, _right, _bottom); \
    ok(EqualRgn(hrgn, hrgnTemp), "Region does not match\n"); \
    DeleteObject(hrgnTemp); \
} while (0)

void Test_ExtCreateRegion_Transform()
{
    struct
    {
        RGNDATA rgndata;
        CHAR data[sizeof(RECT) - 1];
    } RgnDataBuffer;
    PRECT prect = (PRECT)&RgnDataBuffer.rgndata.Buffer;
    const RGNDATA *pRgnData = (const RGNDATA *)&RgnDataBuffer;
    XFORM xform;
    FLOAT eAngle;
    HRGN hrgn;
    RECT rcTemp;

    RgnDataBuffer.rgndata.rdh.dwSize = sizeof(RGNDATAHEADER);
    RgnDataBuffer.rgndata.rdh.iType = RDH_RECTANGLES;
    RgnDataBuffer.rgndata.rdh.nCount = 1;
    RgnDataBuffer.rgndata.rdh.nRgnSize = sizeof(RGNDATAHEADER) + sizeof(RECT);
    RgnDataBuffer.rgndata.rdh.rcBound.left = 0;
    RgnDataBuffer.rgndata.rdh.rcBound.top = 0;
    RgnDataBuffer.rgndata.rdh.rcBound.right = 10;
    RgnDataBuffer.rgndata.rdh.rcBound.bottom = 10;
    prect->left = 0;
    prect->top = 0;
    prect->right = 10;
    prect->bottom = 10;

    SetRectEmpty(&RgnDataBuffer.rgndata.rdh.rcBound);

    hrgn = ExtCreateRegion(NULL, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with without transform\n");
    CheckRectRegion(hrgn, 0, 0, 10, 10);

    InitXFORM(&xform, 1., 0., 0., 1., 0., 0.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with identity transform\n");
    CheckRectRegion(hrgn, 0, 0, 10, 10);

    InitXFORM(&xform, 1., 0., 0., 1., 10., 10.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with offset transform\n");
    CheckRectRegion(hrgn, 10, 10, 20, 20);

    InitXFORM(&xform, 2.5, 0., 0., 1.5, 0., 0.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with scaling transform\n");
    CheckRectRegion(hrgn, 0, 0, 25, 15);

    InitXFORM(&xform, 2.5, 0., 0., 1.5, 20., 40.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with scaling+offset transform\n");
    CheckRectRegion(hrgn, 20, 40, 45, 55);

    InitXFORM(&xform, 1., 10., 0., 1., 0., 0.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with shearing transform\n");
    ok(GetRgnBox(hrgn, &rcTemp) == COMPLEXREGION, "not a complex region\n");
    CheckRect(&rcTemp, 0, 1, 10, 101);

    eAngle = 23.6f;
    InitXFORM(&xform, cosf(eAngle), -sinf(eAngle), sinf(eAngle), cosf(eAngle), 10., 10.);
    hrgn = ExtCreateRegion(&xform, sizeof(RgnDataBuffer), pRgnData);
    ok(hrgn != NULL, "ExtCreateRegion failed with rotating transform\n");
    CheckRectRegion(hrgn, 0, 10, 10, 20);

}

/* Transform a region that is not a rectangle */
static void Test_ExtCreateRegion_Complex(void)
{
    struct
    {
        RGNDATAHEADER rdh;
        RECT rc[2];
    } Data = { { sizeof(RGNDATAHEADER), RDH_RECTANGLES, 2, 2 * sizeof(RECT), { 0, 0, 30, 20 } },
               { { 0, 0, 10, 10 }, { 0, 10, 30, 20 } } };
    static const struct { FLOAT eM11, eM22; RECT rcBox, rc[2]; } s_Tests[] =
    {
        { 2., 2., { 0, 0, 60, 40 }, { { 0, 0, 20, 20 }, { 0, 20, 60, 40 } } },
        { 1., -1., { 0, -20, 30, 0 }, { { 0, -20, 30, -10 }, { 0, -10, 10, 0 } } },
        { -1., 1., { -30, 0, 0, 20 }, { { -10, 0, 0, 10 }, { -30, 10, 0, 20 } } },
        { -2., -2., { -60, -40, 0, 0 }, { { -60, -40, 0, -20 }, { -20, -20, 0, 0 } } },
    };
    XFORM xform;
    HRGN hrgn, hrgn1, hrgn2;
    RECT rc;
    UINT i;

    for (i = 0; i < _countof(s_Tests); ++i)
    {
        InitXFORM(&xform, s_Tests[i].eM11, 0., 0., s_Tests[i].eM22, 0., 0.);
        hrgn = ExtCreateRegion(&xform, sizeof(Data), (const RGNDATA *)&Data);
        ok(hrgn != NULL, "%u: there is no region\n", i);
        ok(GetRgnBox(hrgn, &rc) == COMPLEXREGION, "%u: not a complex region\n", i);
        CheckRect(&rc, s_Tests[i].rcBox.left, s_Tests[i].rcBox.top, s_Tests[i].rcBox.right, s_Tests[i].rcBox.bottom);

        hrgn1 = CreateRectRgnIndirect(&s_Tests[i].rc[0]);
        hrgn2 = CreateRectRgnIndirect(&s_Tests[i].rc[1]);
        CombineRgn(hrgn1, hrgn1, hrgn2, RGN_OR);
        ok(EqualRgn(hrgn, hrgn1), "%u: the region does not match\n", i);
        /* PtInRegion needs the right order of the rectangles */
        ok(PtInRegion(hrgn, s_Tests[i].rc[0].left, s_Tests[i].rc[0].top), "%u: no point\n", i);
        ok(PtInRegion(hrgn, s_Tests[i].rc[1].left, s_Tests[i].rc[1].top), "%u: no point\n", i);
        DeleteObject(hrgn);
        DeleteObject(hrgn1);
        DeleteObject(hrgn2);
    }

    /* Two rectangles next to each other */
    SetRect(&Data.rc[0], 0, 0, 10, 20);
    SetRect(&Data.rc[1], 20, 0, 50, 20);
    for (i = 0; i < 4; ++i)
    {
        InitXFORM(&xform, (i & 1) ? -1. : 1., 0., 0., (i & 2) ? -1. : 1., 0., 0.);
        hrgn = ExtCreateRegion(&xform, sizeof(Data), (const RGNDATA *)&Data);
        SetRect(&rc, (i & 1) ? -10 : 0, (i & 2) ? -20 : 0, (i & 1) ? 0 : 10, (i & 2) ? 0 : 20);
        hrgn1 = CreateRectRgnIndirect(&rc);
        SetRect(&rc, (i & 1) ? -50 : 20, (i & 2) ? -20 : 0, (i & 1) ? -20 : 50, (i & 2) ? 0 : 20);
        hrgn2 = CreateRectRgnIndirect(&rc);
        CombineRgn(hrgn1, hrgn1, hrgn2, RGN_OR);
        ok(EqualRgn(hrgn, hrgn1), "%u: the region does not match\n", i);
        DeleteObject(hrgn);
        DeleteObject(hrgn1);
        DeleteObject(hrgn2);
    }
}

/* Use a region in a DC where y goes up */
static void Test_FillRgn_Mirrored(void)
{
    HDC hdc = CreateCompatibleDC(NULL);
    HBITMAP hbm = CreateBitmap(40, 40, 1, 32, NULL);
    HGDIOBJ hbmOld = SelectObject(hdc, hbm);
    HRGN hrgn = CreateRectRgn(0, 0, 10, 10), hrgn2 = CreateRectRgn(0, 10, 30, 20);

    CombineRgn(hrgn, hrgn, hrgn2, RGN_OR);
    PatBlt(hdc, 0, 0, 40, 40, WHITENESS);
    SetMapMode(hdc, MM_ANISOTROPIC);
    SetWindowExtEx(hdc, 1, 1, NULL);
    SetViewportExtEx(hdc, 1, -1, NULL);
    SetViewportOrgEx(hdc, 0, 30, NULL);
    ok_int(FillRgn(hdc, hrgn, GetStockObject(BLACK_BRUSH)), TRUE);
    SetViewportOrgEx(hdc, 0, 0, NULL);
    SetMapMode(hdc, MM_TEXT);
    ok_long(GetPixel(hdc, 20, 15), RGB(0, 0, 0));
    ok_long(GetPixel(hdc, 5, 25), RGB(0, 0, 0));
    ok_long(GetPixel(hdc, 20, 25), RGB(255, 255, 255));
    ok_long(GetPixel(hdc, 5, 5), RGB(255, 255, 255));

    DeleteObject(hrgn);
    DeleteObject(hrgn2);
    SelectObject(hdc, hbmOld);
    DeleteObject(hbm);
    DeleteDC(hdc);
}

START_TEST(ExtCreateRegion)
{
    Test_ExtCreateRegion_Transform();
    Test_ExtCreateRegion_Complex();
    Test_FillRgn_Mirrored();
}

