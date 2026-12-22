/*
 * COPYRIGHT:         See COPYING in the top level directory
 * PROJECT:           ReactOS win32 subsystem
 * PURPOSE:           Flood filling support
 * FILE:              win32ss/gdi/dib/floodfill.c
 * PROGRAMMER:        Gregor Schneider <grschneider AT gmail DOT com>
 */

#include <win32k.h>

#define NDEBUG
#include <debug.h>

/*
 * Like Windows (FLOODBM / RGNMEMOBJ::bMergeScanline), the flood fill only
 * reads the surface here: it finds the area to fill as a list of rectangles,
 * and the caller paints that area through the driver (EngPaint/DrvBitBlt) like
 * any other fill. Writing the pixels here directly would bypass the driver of
 * a hooked surface, e.g. the multi-display meta surface or a shadowed
 * framebuffer, and the result would never reach the screen.
 *
 * The fill is a scanline fill over a byte map of the bounding box: per pixel
 * whether it is inside the clip region and whether it was already filled.
 */

#define FLOOD_IN_CLIP 0x01
#define FLOOD_FILLED  0x02

typedef struct _FLOODFILL
{
    SURFOBJ *pso;
    PFN_DIB_GetPixel pfnGetPixel;
    POINTL ptlRead; /* add to a map position to get the surface position */
    LONG cx;
    LONG cy;
    PBYTE pjMap;
    ULONG iColor;
    BOOL bBorder;
    POINTL *pptlStack;
    ULONG cStack;
    ULONG cStackMax;
} FLOODFILL, *PFLOODFILL;

static
BOOL
FloodIsCandidate(
    _In_ PFLOODFILL pff,
    _In_ LONG x,
    _In_ LONG y)
{
    ULONG iPixel;

    if (pff->pjMap[y * pff->cx + x] != FLOOD_IN_CLIP)
        return FALSE;

    iPixel = pff->pfnGetPixel(pff->pso, x + pff->ptlRead.x, y + pff->ptlRead.y);

    /* FLOODFILLBORDER: up to the border colour. FLOODFILLSURFACE: the area of that colour */
    return pff->bBorder ? (iPixel != pff->iColor) : (iPixel == pff->iColor);
}

static
BOOL
FloodPush(
    _Inout_ PFLOODFILL pff,
    _In_ LONG x,
    _In_ LONG y)
{
    if (pff->cStack == pff->cStackMax)
    {
        ULONG cNew = pff->cStackMax * 2;
        POINTL *pptlNew = ExAllocatePoolWithTag(PagedPool, cNew * sizeof(POINTL), TAG_DIB);
        if (pptlNew == NULL)
            return FALSE;

        RtlCopyMemory(pptlNew, pff->pptlStack, pff->cStack * sizeof(POINTL));
        ExFreePoolWithTag(pff->pptlStack, TAG_DIB);
        pff->pptlStack = pptlNew;
        pff->cStackMax = cNew;
    }

    pff->pptlStack[pff->cStack].x = x;
    pff->pptlStack[pff->cStack].y = y;
    pff->cStack++;
    return TRUE;
}

/* Push one seed per run of candidates in [xLeft, xRight) of row y */
static
BOOL
FloodPushRuns(
    _Inout_ PFLOODFILL pff,
    _In_ LONG xLeft,
    _In_ LONG xRight,
    _In_ LONG y)
{
    LONG x = xLeft;

    while (x < xRight)
    {
        if (!FloodIsCandidate(pff, x, y))
        {
            x++;
            continue;
        }

        if (!FloodPush(pff, x, y))
            return FALSE;

        while ((x < xRight) && FloodIsCandidate(pff, x, y))
            x++;
    }

    return TRUE;
}

static
BOOL
FloodAddRect(
    _Inout_ PRECTL *pprcl,
    _Inout_ ULONG *pcrclMax,
    _Inout_ ULONG *pcrcl,
    _In_ LONG left,
    _In_ LONG top,
    _In_ LONG right,
    _In_ LONG bottom)
{
    if (*pcrcl == *pcrclMax)
    {
        ULONG cNew = *pcrclMax * 2;
        PRECTL prclNew = ExAllocatePoolWithTag(PagedPool, cNew * sizeof(RECTL), TAG_DIB);
        if (prclNew == NULL)
            return FALSE;

        RtlCopyMemory(prclNew, *pprcl, *pcrcl * sizeof(RECTL));
        ExFreePoolWithTag(*pprcl, TAG_DIB);
        *pprcl = prclNew;
        *pcrclMax = cNew;
    }

    RECTL_vSetRect(&(*pprcl)[*pcrcl], left, top, right, bottom);
    (*pcrcl)++;
    return TRUE;
}

/*
 * Finds the area a flood fill paints: the pixels 4-connected to pptlStart that
 * lie inside the clip region and match the fill rule.
 *
 * pso:        readable bitmap holding the pixels.
 * prgnClip:   where the fill may go. All coordinates but the bitmap's are in
 *             the coordinates of this region.
 * prclBounds: the part of the region to work in; must be readable through
 *             pso at offset pptlRead.
 * pptlRead:   added to a position to get its position in pso.
 *
 * On success *pprcl is a y-x banded list of *pcrcl rectangles (free with
 * ExFreePoolWithTag(TAG_DIB)) and *prclArea their bounds. It returns FALSE if
 * the start pixel does not start a fill (FLOODFILLBORDER: it has the border
 * colour, FLOODFILLSURFACE: it does not have the surface colour) or on failure.
 */
BOOL
DIB_bFloodFillArea(
    _In_ SURFOBJ *pso,
    _In_ PREGION prgnClip,
    _In_ const RECTL *prclBounds,
    _In_ const POINTL *pptlRead,
    _In_ const POINTL *pptlStart,
    _In_ ULONG iColor,
    _In_ UINT iFillType,
    _Out_ PRECTL *pprcl,
    _Out_ ULONG *pcrcl,
    _Out_ PRECTL prclArea)
{
    FLOODFILL ff;
    PRECTL prcl = NULL;
    ULONG crcl = 0, crclMax = 16, i, iBand = 0, cBand = 0;
    LONG x, y, xLeft, xRight;
    BOOL bResult = FALSE;

    ASSERT((iFillType == FLOODFILLBORDER) || (iFillType == FLOODFILLSURFACE));
    ASSERT(RECTL_bPointInRect(prclBounds, pptlStart->x, pptlStart->y));

    *pprcl = NULL;
    *pcrcl = 0;
    RECTL_vSetEmptyRect(prclArea);

    ff.pso = pso;
    ff.pfnGetPixel = DibFunctionsForBitmapFormat[pso->iBitmapFormat].DIB_GetPixel;
    ff.ptlRead.x = prclBounds->left + pptlRead->x;
    ff.ptlRead.y = prclBounds->top + pptlRead->y;
    ff.cx = prclBounds->right - prclBounds->left;
    ff.cy = prclBounds->bottom - prclBounds->top;
    ff.iColor = iColor;
    ff.bBorder = (iFillType == FLOODFILLBORDER);
    ff.cStack = 0;
    ff.cStackMax = 64;

    ff.pjMap = ExAllocatePoolWithTag(PagedPool, ff.cx * ff.cy, TAG_DIB);
    ff.pptlStack = ExAllocatePoolWithTag(PagedPool, ff.cStackMax * sizeof(POINTL), TAG_DIB);
    prcl = ExAllocatePoolWithTag(PagedPool, crclMax * sizeof(RECTL), TAG_DIB);
    if ((ff.pjMap == NULL) || (ff.pptlStack == NULL) || (prcl == NULL))
        goto Cleanup;

    /* Mark the pixels inside the clip region */
    RtlZeroMemory(ff.pjMap, ff.cx * ff.cy);
    for (i = 0; i < prgnClip->rdh.nCount; i++)
    {
        RECTL rcl;

        if (!RECTL_bIntersectRect(&rcl, &prgnClip->Buffer[i], prclBounds))
            continue;

        for (y = rcl.top; y < rcl.bottom; y++)
        {
            RtlFillMemory(&ff.pjMap[(y - prclBounds->top) * ff.cx + (rcl.left - prclBounds->left)],
                          rcl.right - rcl.left,
                          FLOOD_IN_CLIP);
        }
    }

    x = pptlStart->x - prclBounds->left;
    y = pptlStart->y - prclBounds->top;
    if (!FloodIsCandidate(&ff, x, y))
        goto Cleanup;

    /* Scanline fill: each seed grows to its whole run, which seeds the rows above and below */
    if (!FloodPush(&ff, x, y))
        goto Cleanup;

    while (ff.cStack > 0)
    {
        ff.cStack--;
        x = ff.pptlStack[ff.cStack].x;
        y = ff.pptlStack[ff.cStack].y;
        if (!FloodIsCandidate(&ff, x, y))
            continue;

        for (xLeft = x; (xLeft > 0) && FloodIsCandidate(&ff, xLeft - 1, y); xLeft--);
        for (xRight = x + 1; (xRight < ff.cx) && FloodIsCandidate(&ff, xRight, y); xRight++);

        for (x = xLeft; x < xRight; x++)
            ff.pjMap[y * ff.cx + x] |= FLOOD_FILLED;

        if ((y > 0) && !FloodPushRuns(&ff, xLeft, xRight, y - 1))
            goto Cleanup;
        if ((y + 1 < ff.cy) && !FloodPushRuns(&ff, xLeft, xRight, y + 1))
            goto Cleanup;
    }

    /* Emit the filled runs as y-x bands; a row with the runs of the band above extends it */
    for (y = 0; y < ff.cy; y++)
    {
        ULONG iRow = crcl;
        PBYTE pjRow = &ff.pjMap[y * ff.cx];

        for (x = 0; x < ff.cx; x++)
        {
            if (!(pjRow[x] & FLOOD_FILLED))
                continue;

            for (xRight = x + 1; (xRight < ff.cx) && (pjRow[xRight] & FLOOD_FILLED); xRight++);

            if (!FloodAddRect(&prcl, &crclMax, &crcl,
                              x + prclBounds->left, y + prclBounds->top,
                              xRight + prclBounds->left, y + 1 + prclBounds->top))
            {
                goto Cleanup;
            }
            x = xRight;
        }

        if (crcl == iRow)
            continue;

        /* Same runs as the band ending on the row above? */
        if ((cBand == crcl - iRow) &&
            (prcl[iBand].bottom == y + prclBounds->top))
        {
            for (i = 0; i < cBand; i++)
            {
                if ((prcl[iBand + i].left != prcl[iRow + i].left) ||
                    (prcl[iBand + i].right != prcl[iRow + i].right))
                {
                    break;
                }
            }

            if (i == cBand)
            {
                for (i = 0; i < cBand; i++)
                    prcl[iBand + i].bottom++;
                crcl = iRow;
                continue;
            }
        }

        iBand = iRow;
        cBand = crcl - iRow;
    }

    ASSERT(crcl > 0);
    *prclArea = prcl[0];
    for (i = 1; i < crcl; i++)
        RECTL_bUnionRect(prclArea, prclArea, &prcl[i]);

    *pprcl = prcl;
    *pcrcl = crcl;
    prcl = NULL;
    bResult = TRUE;

Cleanup:
    if (prcl)
        ExFreePoolWithTag(prcl, TAG_DIB);
    if (ff.pptlStack)
        ExFreePoolWithTag(ff.pptlStack, TAG_DIB);
    if (ff.pjMap)
        ExFreePoolWithTag(ff.pjMap, TAG_DIB);
    return bResult;
}
