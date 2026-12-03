/*
 * PROJECT:     ReactOS shell32
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Shell Icon Cache (SIC)
 * COPYRIGHT:   Copyright 1998, 1999 Juergen Schmied
 *              Copyright 2025 Katayama Hirofumi MZ (katayama.hirofumi.mz@gmail.com)
 */

#include "precomp.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

/********************** THE ICON CACHE ********************************/

#define INVALID_INDEX -1

typedef struct
{
    LPWSTR sSourceFile;    /* file (not path!) containing the icon */
    DWORD dwSourceIndex;    /* index within the file, if it is a resoure ID it will be negated */
    DWORD dwListIndex;    /* index within the iconlist */
    DWORD dwFlags;        /* GIL_* flags */
    DWORD dwAccessTime;
} SIC_ENTRY, * LPSIC_ENTRY;

static HDPA        sic_hdpa = 0;

static HIMAGELIST ShellSmallIconList;
static HIMAGELIST ShellBigIconList;
INT ShellSmallIconSize = 0;
INT ShellLargeIconSize = 0;
INT ShellIconBPP = 0; // Bits Per Pixel

namespace
{
extern CRITICAL_SECTION SHELL32_SicCS;
CRITICAL_SECTION_DEBUG critsect_debug =
{
    0, 0, &SHELL32_SicCS,
    { &critsect_debug.ProcessLocksList, &critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": SHELL32_SicCS") }
};
CRITICAL_SECTION SHELL32_SicCS = { &critsect_debug, -1, 0, 0, 0, 0 };
}

// Load metric value from registry
static INT
SIC_GetMetricsValue(
    _In_ PCWSTR pszValueName,
    _In_ INT nDefaultValue)
{
    WCHAR szValue[64];
    DWORD cbValue = sizeof(szValue);
    DWORD error = SHGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop\\WindowMetrics",
                              pszValueName, NULL, szValue, &cbValue);
    if (error)
        return nDefaultValue;
    szValue[_countof(szValue) - 1] = UNICODE_NULL; // Avoid buffer overrun
    return _wtoi(szValue);
}

static INT
SIC_GetLargeIconSize(VOID)
{
    // NOTE: Shell icon size is always square
    INT nDefaultSize = GetSystemMetrics(SM_CXICON);
    INT nIconSize = SIC_GetMetricsValue(L"Shell Icon Size", nDefaultSize);
    return (nIconSize > 0) ? nIconSize : nDefaultSize;
}

static INT
SIC_GetSmallIconSize(VOID)
{
    // NOTE: Shell icon size is always square
    INT nDefaultSize = GetSystemMetrics(SM_CXSMICON);
    INT nIconSize = SIC_GetMetricsValue(L"Shell Small Icon Size", nDefaultSize);
    return (nIconSize > 0) ? nIconSize : nDefaultSize;
}

static INT
SIC_GetIconBPP(VOID) // Bits Per Pixel
{
    INT nDefaultBPP = SHGetCurColorRes();
    INT nIconBPP = SIC_GetMetricsValue(L"Shell Icon BPP", nDefaultBPP);
    return (nIconBPP > 0) ? nIconBPP : nDefaultBPP;
}

/*****************************************************************************
 * SIC_CompareEntries
 *
 * NOTES
 *  Callback for DPA_Search
 */
static INT CALLBACK SIC_CompareEntries( LPVOID p1, LPVOID p2, LPARAM lparam)
{    LPSIC_ENTRY e1 = (LPSIC_ENTRY)p1, e2 = (LPSIC_ENTRY)p2;

    TRACE("%p %p %8lx\n", p1, p2, lparam);

    /* Icons in the cache are keyed by the name of the file they are
     * loaded from, their resource index and the fact if they have a shortcut
     * icon overlay or not.
     */
    /* first the faster one */
    if (e1->dwSourceIndex != e2->dwSourceIndex)
      return (e1->dwSourceIndex < e2->dwSourceIndex) ? -1 : 1;

    if ((e1->dwFlags & GIL_FORSHORTCUT) != (e2->dwFlags & GIL_FORSHORTCUT))
      return ((e1->dwFlags & GIL_FORSHORTCUT) < (e2->dwFlags & GIL_FORSHORTCUT)) ? -1 : 1;

    return _wcsicmp(e1->sSourceFile,e2->sSourceFile);
}

/* The cache key of an icon file: its full path. "*" is not a file but the
 * GIL_NOTFILENAME marker for "the index is a system image list index", so it
 * must not be made relative to the current directory. */
static void SIC_GetKeyPath(LPCWSTR sSourceFile, LPWSTR path, UINT cchPath)
{
    if (sSourceFile[0] == L'*' && !sSourceFile[1])
        StringCchCopyW(path, cchPath, sSourceFile);
    else if (!GetFullPathNameW(sSourceFile, cchPath, path, NULL))
        StringCchCopyW(path, cchPath, sSourceFile);
}

/* declare SIC_LoadOverlayIcon() */
static int SIC_LoadOverlayIcon(int icon_idx);

/*****************************************************************************
 * SIC_OverlayShortcutImage            [internal]
 *
 * NOTES
 *  Creates a new icon as a copy of the passed-in icon, overlayed with a
 *  shortcut image.
 * FIXME: This should go to the ImageList implementation!
 */
static HICON SIC_OverlayShortcutImage(HICON SourceIcon, BOOL large)
{
    ICONINFO ShortcutIconInfo, TargetIconInfo;
    HICON ShortcutIcon = NULL, TargetIcon;
    BITMAP TargetBitmapInfo, ShortcutBitmapInfo;
    HDC ShortcutDC = NULL,
      TargetDC = NULL;
    HBITMAP OldShortcutBitmap = NULL,
      OldTargetBitmap = NULL;

    static int s_imgListIdx = -1;
    ZeroMemory(&ShortcutIconInfo, sizeof(ShortcutIconInfo));
    ZeroMemory(&TargetIconInfo, sizeof(TargetIconInfo));

    /* Get information about the source icon and shortcut overlay.
     * We will write over the source bitmaps to get the final ones */
    if (! GetIconInfo(SourceIcon, &TargetIconInfo))
        return NULL;

    /* Is it possible with the ImageList implementation? */
    if(!TargetIconInfo.hbmColor)
    {
        /* Maybe we'll support this at some point */
        FIXME("1bpp icon wants its overlay!\n");
        goto fail;
    }

    if(!GetObjectW(TargetIconInfo.hbmColor, sizeof(BITMAP), &TargetBitmapInfo))
    {
        goto fail;
    }

    /* search for the shortcut icon only once */
    if (s_imgListIdx == -1)
        s_imgListIdx = SIC_LoadOverlayIcon(IDI_SHELL_SHORTCUT - 1);

    if (s_imgListIdx != -1)
    {
        if (large)
            ShortcutIcon = ImageList_GetIcon(ShellBigIconList, s_imgListIdx, ILD_TRANSPARENT);
        else
            ShortcutIcon = ImageList_GetIcon(ShellSmallIconList, s_imgListIdx, ILD_TRANSPARENT);
    } else
        ShortcutIcon = NULL;

    if (!ShortcutIcon || !GetIconInfo(ShortcutIcon, &ShortcutIconInfo))
    {
        goto fail;
    }

    /* Is it possible with the ImageLists ? */
    if(!ShortcutIconInfo.hbmColor)
    {
        /* Maybe we'll support this at some point */
        FIXME("Should draw 1bpp overlay!\n");
        goto fail;
    }

    if(!GetObjectW(ShortcutIconInfo.hbmColor, sizeof(BITMAP), &ShortcutBitmapInfo))
    {
        goto fail;
    }

    /* Setup the masks */
    ShortcutDC = CreateCompatibleDC(NULL);
    if (NULL == ShortcutDC) goto fail;
    OldShortcutBitmap = (HBITMAP)SelectObject(ShortcutDC, ShortcutIconInfo.hbmMask);
    if (NULL == OldShortcutBitmap) goto fail;

    TargetDC = CreateCompatibleDC(NULL);
    if (NULL == TargetDC) goto fail;
    OldTargetBitmap = (HBITMAP)SelectObject(TargetDC, TargetIconInfo.hbmMask);
    if (NULL == OldTargetBitmap) goto fail;

    /* Create the complete mask by ANDing the source and shortcut masks.
     * NOTE: in an ImageList, all icons have the same dimensions */
    if (!BitBlt(TargetDC, 0, 0, ShortcutBitmapInfo.bmWidth, ShortcutBitmapInfo.bmHeight,
                ShortcutDC, 0, 0, SRCAND))
    {
      goto fail;
    }

    /*
     * We must remove or add the alpha component to the shortcut overlay:
     * If we don't, SRCCOPY will copy it to our resulting icon, resulting in a
     * partially transparent icons where it shouldn't be, and to an invisible icon
     * if the underlying icon don't have any alpha channel information. (16bpp only icon for instance).
     * But if the underlying icon has alpha channel information, then we must mark the overlay information
     * as opaque.
     * NOTE: This code sucks(tm) and should belong to the ImageList implementation.
     * NOTE2: there are better ways to do this.
     */
    if(ShortcutBitmapInfo.bmBitsPixel == 32)
    {
        BOOL add_alpha;
        BYTE buffer[sizeof(BITMAPINFO) + 256 * sizeof(RGBQUAD)];
        BITMAPINFO* lpbmi = (BITMAPINFO*)buffer;
        PVOID bits;
        PULONG pixel;
        INT i, j;

        /* Find if the source bitmap has an alpha channel */
        if(TargetBitmapInfo.bmBitsPixel != 32) add_alpha = FALSE;
        else
        {
            ZeroMemory(buffer, sizeof(buffer));
            lpbmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            lpbmi->bmiHeader.biWidth = TargetBitmapInfo.bmWidth;
            lpbmi->bmiHeader.biHeight = TargetBitmapInfo.bmHeight;
            lpbmi->bmiHeader.biPlanes = 1;
            lpbmi->bmiHeader.biBitCount = 32;

            bits = HeapAlloc(GetProcessHeap(), 0, TargetBitmapInfo.bmHeight * TargetBitmapInfo.bmWidthBytes);

            if(!bits) goto fail;

            if(!GetDIBits(TargetDC, TargetIconInfo.hbmColor, 0, TargetBitmapInfo.bmHeight, bits, lpbmi, DIB_RGB_COLORS))
            {
                ERR("GetBIBits failed!\n");
                HeapFree(GetProcessHeap(), 0, bits);
                goto fail;
            }

            i = j = 0;
            pixel = (PULONG)bits;

            for(i=0; i<TargetBitmapInfo.bmHeight; i++)
            {
                for(j=0; j<TargetBitmapInfo.bmWidth; j++)
                {
                    add_alpha = (*pixel++ & 0xFF000000) != 0;
                    if(add_alpha) break;
                }
                if(add_alpha) break;
            }
            HeapFree(GetProcessHeap(), 0, bits);
        }

        /* Allocate the bits */
        bits = HeapAlloc(GetProcessHeap(), 0, ShortcutBitmapInfo.bmHeight*ShortcutBitmapInfo.bmWidthBytes);
        if(!bits) goto fail;

        ZeroMemory(buffer, sizeof(buffer));
        lpbmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        lpbmi->bmiHeader.biWidth = ShortcutBitmapInfo.bmWidth;
        lpbmi->bmiHeader.biHeight = ShortcutBitmapInfo.bmHeight;
        lpbmi->bmiHeader.biPlanes = 1;
        lpbmi->bmiHeader.biBitCount = 32;

        if(!GetDIBits(TargetDC, ShortcutIconInfo.hbmColor, 0, ShortcutBitmapInfo.bmHeight, bits, lpbmi, DIB_RGB_COLORS))
        {
            ERR("GetBIBits failed!\n");
            HeapFree(GetProcessHeap(), 0, bits);
            goto fail;
        }

        pixel = (PULONG)bits;
        /* Remove alpha channel component or make it totally opaque */
        for(i=0; i<ShortcutBitmapInfo.bmHeight; i++)
        {
            for(j=0; j<ShortcutBitmapInfo.bmWidth; j++)
            {
                if(add_alpha) *pixel++ |= 0xFF000000;
                else *pixel++ &= 0x00FFFFFF;
            }
        }

        /* GetDIBits return BI_BITFIELDS with masks set to 0, and SetDIBits fails when masks are 0. The irony... */
        lpbmi->bmiHeader.biCompression = BI_RGB;

        /* Set the bits again */
        if(!SetDIBits(TargetDC, ShortcutIconInfo.hbmColor, 0, ShortcutBitmapInfo.bmHeight, bits, lpbmi, DIB_RGB_COLORS))
        {
            ERR("SetBIBits failed!, %lu\n", GetLastError());
            HeapFree(GetProcessHeap(), 0, bits);
            goto fail;
        }
        HeapFree(GetProcessHeap(), 0, bits);
    }

    /* Now do the copy. We overwrite the original icon data */
    if (NULL == SelectObject(ShortcutDC, ShortcutIconInfo.hbmColor) ||
        NULL == SelectObject(TargetDC, TargetIconInfo.hbmColor))
        goto fail;
    if (!MaskBlt(TargetDC, 0, 0, ShortcutBitmapInfo.bmWidth, ShortcutBitmapInfo.bmHeight,
                 ShortcutDC, 0, 0, ShortcutIconInfo.hbmMask, 0, 0,
                 MAKEROP4(0xAA0000, SRCCOPY)))
    {
        goto fail;
    }

    /* Clean up, we're not goto'ing to 'fail' after this so we can be lazy and not set
       handles to NULL */
    SelectObject(TargetDC, OldTargetBitmap);
    DeleteDC(TargetDC);
    SelectObject(ShortcutDC, OldShortcutBitmap);
    DeleteDC(ShortcutDC);

    /* Create the icon using the bitmaps prepared earlier */
    TargetIcon = CreateIconIndirect(&TargetIconInfo);

    /* CreateIconIndirect copies the bitmaps, so we can release our bitmaps now */
    DeleteObject(TargetIconInfo.hbmColor);
    DeleteObject(TargetIconInfo.hbmMask);
    /* Delete what GetIconInfo gave us */
    DeleteObject(ShortcutIconInfo.hbmColor);
    DeleteObject(ShortcutIconInfo.hbmMask);
    DestroyIcon(ShortcutIcon);

    return TargetIcon;

fail:
    /* Clean up scratch resources we created */
    if (NULL != OldTargetBitmap) SelectObject(TargetDC, OldTargetBitmap);
    if (NULL != TargetDC) DeleteDC(TargetDC);
    if (NULL != OldShortcutBitmap) SelectObject(ShortcutDC, OldShortcutBitmap);
    if (NULL != ShortcutDC) DeleteDC(ShortcutDC);
    if (NULL != TargetIconInfo.hbmColor) DeleteObject(TargetIconInfo.hbmColor);
    if (NULL != TargetIconInfo.hbmMask) DeleteObject(TargetIconInfo.hbmMask);
    if (NULL != ShortcutIconInfo.hbmColor) DeleteObject(ShortcutIconInfo.hbmColor);
    if (NULL != ShortcutIconInfo.hbmMask) DeleteObject(ShortcutIconInfo.hbmMask);
    if (NULL != ShortcutIcon) DestroyIcon(ShortcutIcon);

    return NULL;
}

/*****************************************************************************
 * SIC_IconAppend            [internal]
 *
 * NOTES
 *  appends an icon pair to the end of the cache
 */
static INT SIC_IconAppend (LPCWSTR sSourceFile, INT dwSourceIndex, HICON hSmallIcon, HICON hBigIcon, DWORD dwFlags)
{
    LPSIC_ENTRY lpsice;
    INT ret, index, index1, indexDPA;
    WCHAR path[MAX_PATH];
    TRACE("%s %i %p %p\n", debugstr_w(sSourceFile), dwSourceIndex, hSmallIcon ,hBigIcon);

    lpsice = (LPSIC_ENTRY) SHAlloc (sizeof (SIC_ENTRY));

    SIC_GetKeyPath(sSourceFile, path, _countof(path));
    lpsice->sSourceFile = (LPWSTR)HeapAlloc( GetProcessHeap(), 0, (wcslen(path)+1)*sizeof(WCHAR) );
    wcscpy( lpsice->sSourceFile, path );

    lpsice->dwSourceIndex = dwSourceIndex;
    lpsice->dwFlags = dwFlags;

    EnterCriticalSection(&SHELL32_SicCS);

    /* Icons are loaded outside the lock (SIC_GetIconIndex): another thread
     * may have added the same one meanwhile */
    index = DPA_Search(sic_hdpa, lpsice, 0, SIC_CompareEntries, 0, DPAS_SORTED);
    if (index != -1)
    {
        ret = ((LPSIC_ENTRY)DPA_GetPtr(sic_hdpa, index))->dwListIndex;
        LeaveCriticalSection(&SHELL32_SicCS);
        HeapFree(GetProcessHeap(), 0, lpsice->sSourceFile);
        SHFree(lpsice);
        return ret;
    }

    indexDPA = DPA_Search (sic_hdpa, lpsice, 0, SIC_CompareEntries, 0, DPAS_SORTED|DPAS_INSERTAFTER);
    indexDPA = DPA_InsertPtr(sic_hdpa, indexDPA, lpsice);
    if ( -1 == indexDPA )
    {
        ret = INVALID_INDEX;
        goto leave;
    }

    index = ImageList_AddIcon (ShellSmallIconList, hSmallIcon);
    index1= ImageList_AddIcon (ShellBigIconList, hBigIcon);

    /* Something went wrong when allocating a new image in the list. Abort. */
    if((index == -1) || (index1 == -1))
    {
        WARN("Something went wrong when adding the icon to the list: small - 0x%x, big - 0x%x.\n",
            index, index1);
        if(index != -1) ImageList_Remove(ShellSmallIconList, index);
        if(index1 != -1) ImageList_Remove(ShellBigIconList, index1);
        ret = INVALID_INDEX;
        goto leave;
    }

    if (index!=index1)
    {
        FIXME("iconlists out of sync 0x%x 0x%x\n", index, index1);
        /* What to do ???? */
    }
    lpsice->dwListIndex = index;
    ret = lpsice->dwListIndex;

leave:
    if(ret == INVALID_INDEX)
    {
        if(indexDPA != -1) DPA_DeletePtr(sic_hdpa, indexDPA);
        HeapFree(GetProcessHeap(), 0, lpsice->sSourceFile);
        SHFree(lpsice);
    }
    LeaveCriticalSection(&SHELL32_SicCS);
    return ret;
}
/****************************************************************************
 * SIC_LoadIcon                [internal]
 *
 * NOTES
 *  gets small/big icon by number from a file
 */
static INT SIC_AddIcons(LPCWSTR sSourceFile, INT dwSourceIndex, HICON hiconLarge, HICON hiconSmall, DWORD dwFlags)
{
    UINT ret;

    if (!hiconLarge || !hiconSmall)
    {
        WARN("failure loading icon %i from %s (%p %p)\n", dwSourceIndex, debugstr_w(sSourceFile), hiconLarge, hiconSmall);
        if(hiconLarge) DestroyIcon(hiconLarge);
        if(hiconSmall) DestroyIcon(hiconSmall);
        return INVALID_INDEX;
    }

    if (0 != (dwFlags & GIL_FORSHORTCUT))
    {
        HICON hiconLargeShortcut = SIC_OverlayShortcutImage(hiconLarge, TRUE);
        HICON hiconSmallShortcut = SIC_OverlayShortcutImage(hiconSmall, FALSE);
        if (NULL != hiconLargeShortcut && NULL != hiconSmallShortcut)
        {
            DestroyIcon(hiconLarge);
            DestroyIcon(hiconSmall);
            hiconLarge = hiconLargeShortcut;
            hiconSmall = hiconSmallShortcut;
        }
        else
        {
            WARN("Failed to create shortcut overlayed icons\n");
            if (NULL != hiconLargeShortcut) DestroyIcon(hiconLargeShortcut);
            if (NULL != hiconSmallShortcut) DestroyIcon(hiconSmallShortcut);
            dwFlags &= ~ GIL_FORSHORTCUT;
        }
    }

    ret = SIC_IconAppend (sSourceFile, dwSourceIndex, hiconSmall, hiconLarge, dwFlags);
    DestroyIcon(hiconLarge);
    DestroyIcon(hiconSmall);
    return ret;
}

static INT SIC_LoadIcon (LPCWSTR sSourceFile, INT dwSourceIndex, DWORD dwFlags)
{
    HICON hiconLarge = NULL, hiconSmall = NULL;

    PrivateExtractIconsW(sSourceFile, dwSourceIndex, ShellLargeIconSize, ShellLargeIconSize,
                         &hiconLarge, NULL, 1, LR_COPYFROMRESOURCE);
    PrivateExtractIconsW(sSourceFile, dwSourceIndex, ShellSmallIconSize, ShellSmallIconSize,
                         &hiconSmall, NULL, 1, LR_COPYFROMRESOURCE);

    return SIC_AddIcons(sSourceFile, dwSourceIndex, hiconLarge, hiconSmall, dwFlags);
}

/* GIL_NOTFILENAME + "*": iListIndex already is a system image list index.
 * Plain icons are used as they are; the shortcut variant (overlay baked in,
 * see SIC_OverlayShortcutImage) is made once and cached under the "*" key. */
static INT SIC_GetIconIndexForListIndex(INT iListIndex, DWORD dwFlags)
{
    SIC_ENTRY sice;
    INT index, ret;

    if (!(dwFlags & GIL_FORSHORTCUT))
        return iListIndex;

    sice.sSourceFile = const_cast<LPWSTR>(L"*");
    sice.dwSourceIndex = iListIndex;
    sice.dwFlags = dwFlags;

    EnterCriticalSection(&SHELL32_SicCS);
    index = DPA_Search(sic_hdpa, &sice, 0, SIC_CompareEntries, 0, DPAS_SORTED);
    if (index != INVALID_INDEX)
        ret = ((LPSIC_ENTRY)DPA_GetPtr(sic_hdpa, index))->dwListIndex;
    else
        ret = SIC_AddIcons(L"*", iListIndex,
                           ImageList_GetIcon(ShellBigIconList, iListIndex, ILD_NORMAL),
                           ImageList_GetIcon(ShellSmallIconList, iListIndex, ILD_NORMAL),
                           dwFlags);
    LeaveCriticalSection(&SHELL32_SicCS);
    return ret;
}
/*****************************************************************************
 * SIC_GetIconIndex            [internal]
 *
 * Parameters
 *    sSourceFile    [IN]    filename of file containing the icon
 *    index        [IN]    index/resID (negated) in this file
 *
 * NOTES
 *  look in the cache for a proper icon. if not available the icon is taken
 *  from the file and cached
 */
/* The cached icon only, INVALID_INDEX when it has not been loaded yet */
INT SIC_LookupIconIndex(LPCWSTR sSourceFile, INT dwSourceIndex, DWORD dwFlags)
{
    SIC_ENTRY sice;
    INT ret = INVALID_INDEX, index;
    WCHAR path[MAX_PATH];

    SIC_GetKeyPath(sSourceFile, path, _countof(path));
    sice.sSourceFile = path;
    sice.dwSourceIndex = dwSourceIndex;
    sice.dwFlags = dwFlags;

    if (!sic_hdpa)
        SIC_Initialize();

    EnterCriticalSection(&SHELL32_SicCS);
    index = DPA_Search(sic_hdpa, &sice, 0, SIC_CompareEntries, 0, DPAS_SORTED);
    if (index != INVALID_INDEX)
        ret = ((LPSIC_ENTRY)DPA_GetPtr(sic_hdpa, index))->dwListIndex;
    LeaveCriticalSection(&SHELL32_SicCS);
    return ret;
}

INT SIC_GetIconIndex (LPCWSTR sSourceFile, INT dwSourceIndex, DWORD dwFlags )
{
    INT ret;

    TRACE("%s %i\n", debugstr_w(sSourceFile), dwSourceIndex);

    ret = SIC_LookupIconIndex(sSourceFile, dwSourceIndex, dwFlags);
    if (ret != INVALID_INDEX)
        return ret;

    /* Not under the lock: reading icons from a file takes a while, and a
     * background icon task must not hold up the threads that find theirs
     * in the cache */
    return SIC_LoadIcon(sSourceFile, dwSourceIndex, dwFlags);
}

/*****************************************************************************
 * SIC_Initialize            [internal]
 */
BOOL SIC_Initialize(void)
{
    HICON hSm = NULL, hLg = NULL;
    INT bpp;
    DWORD ilMask;
    BOOL result = FALSE;

    TRACE("Entered SIC_Initialize\n");

    if (sic_hdpa)
    {
        TRACE("Icon cache already initialized\n");
        return TRUE;
    }

    sic_hdpa = DPA_Create(16);
    if (!sic_hdpa)
    {
        return FALSE;
    }

    ShellSmallIconSize = SIC_GetSmallIconSize();
    ShellLargeIconSize = SIC_GetLargeIconSize();

    bpp = ShellIconBPP = SIC_GetIconBPP(); // Bits Per Pixel
    if (bpp <= 4)
        ilMask = ILC_COLOR4;
    else if (bpp <= 8)
        ilMask = ILC_COLOR8;
    else if (bpp <= 16)
        ilMask = ILC_COLOR16;
    else if (bpp <= 24)
        ilMask = ILC_COLOR24;
    else if (bpp <= 32)
        ilMask = ILC_COLOR32;
    else
        ilMask = ILC_COLOR;

    ilMask |= ILC_MASK;

    ShellSmallIconList = ImageList_Create(ShellSmallIconSize, ShellSmallIconSize, ilMask, 100, 100);
    if (!ShellSmallIconList)
    {
        ERR("Failed to create the small icon list.\n");
        goto end;
    }

    ShellBigIconList = ImageList_Create(ShellLargeIconSize, ShellLargeIconSize, ilMask, 100, 100);
    if (!ShellBigIconList)
    {
        ERR("Failed to create the big icon list.\n");
        goto end;
    }

    /* Load the document icon, which is used as the default if an icon isn't found. */
    hSm = (HICON)LoadImageW(shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_FILE),
                            IMAGE_ICON, ShellSmallIconSize, ShellSmallIconSize,
                            LR_SHARED | LR_DEFAULTCOLOR);
    if (!hSm)
    {
        ERR("Failed to load small IDI_SHELL_FILE icon!\n");
        goto end;
    }

    hLg = (HICON)LoadImageW(shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_FILE),
                            IMAGE_ICON, ShellLargeIconSize, ShellLargeIconSize,
                            LR_SHARED | LR_DEFAULTCOLOR);
    if (!hLg)
    {
        ERR("Failed to load large IDI_SHELL_FILE icon!\n");
        goto end;
    }

    if(SIC_IconAppend(swShell32Name, IDI_SHELL_FILE-1, hSm, hLg, 0) == INVALID_INDEX)
    {
        ERR("Failed to add IDI_SHELL_FILE icon to cache.\n");
        goto end;
    }
    if(SIC_IconAppend(swShell32Name, -IDI_SHELL_FILE, hSm, hLg, 0) == INVALID_INDEX)
    {
        ERR("Failed to add IDI_SHELL_FILE icon to cache.\n");
        goto end;
    }

    /* Everything went fine */
    result = TRUE;

end:
    /* The image list keeps a copy of the icons, we must destroy them */
    if(hSm) DestroyIcon(hSm);
    if(hLg) DestroyIcon(hLg);

    /* Clean everything if something went wrong */
    if(!result)
    {
        if(sic_hdpa) DPA_Destroy(sic_hdpa);
        if(ShellSmallIconList) ImageList_Destroy(ShellSmallIconList);
        if(ShellBigIconList) ImageList_Destroy(ShellSmallIconList);
        sic_hdpa = NULL;
        ShellSmallIconList = NULL;
        ShellBigIconList = NULL;
    }

    TRACE("hIconSmall=%p hIconBig=%p\n",ShellSmallIconList, ShellBigIconList);

    return result;
}

/*************************************************************************
 * SIC_Destroy
 *
 * frees the cache
 */
static INT CALLBACK sic_free( LPVOID ptr, LPVOID lparam )
{
    HeapFree(GetProcessHeap(), 0, ((LPSIC_ENTRY)ptr)->sSourceFile);
    SHFree(ptr);
    return TRUE;
}

void SIC_Destroy(void)
{
    TRACE("\n");

    EnterCriticalSection(&SHELL32_SicCS);

    if (sic_hdpa) DPA_DestroyCallback(sic_hdpa, sic_free, NULL );

    sic_hdpa = NULL;
    ImageList_Destroy(ShellSmallIconList);
    ShellSmallIconList = 0;
    ImageList_Destroy(ShellBigIconList);
    ShellBigIconList = 0;

    LeaveCriticalSection(&SHELL32_SicCS);
    //DeleteCriticalSection(&SHELL32_SicCS); //static
}

/*****************************************************************************
 * SIC_LoadOverlayIcon            [internal]
 *
 * Load a shell overlay icon and return its icon cache index.
 */
static int SIC_LoadOverlayIcon(int icon_idx)
{
    WCHAR buffer[1024];
    LPWSTR iconPath;
    int iconIdx;

    iconPath = swShell32Name;    /* default: load icon from shell32.dll */
    iconIdx = icon_idx;

    if (HLM_GetIconW(icon_idx, buffer, _countof(buffer), &iconIdx))
    {
        iconPath = buffer;
    }
    else
    {
        WARN("Failed to load icon with index %d, using default one\n", icon_idx);
    }

    if (!sic_hdpa)
        SIC_Initialize();

    return SIC_LoadIcon(iconPath, iconIdx, 0);
}

/*************************************************************************
 * Shell_GetImageLists            [SHELL32.71]
 *
 * PARAMETERS
 *  imglist[1|2] [OUT] pointer which receives imagelist handles
 *
 */
BOOL WINAPI Shell_GetImageLists(HIMAGELIST * lpBigList, HIMAGELIST * lpSmallList)
{
    TRACE("(%p,%p)\n",lpBigList,lpSmallList);

    if (!sic_hdpa)
        SIC_Initialize();

    if (lpBigList)
        *lpBigList = ShellBigIconList;

    if (lpSmallList)
        *lpSmallList = ShellSmallIconList;

    return TRUE;
}
/*************************************************************************
 * PidlToSicIndex            [INTERNAL]
 *
 * PARAMETERS
 *    sh    [IN]    IShellFolder
 *    pidl    [IN]
 *    bBigIcon [IN]
 *    uFlags    [IN]    GIL_*
 *    pIndex    [OUT]    index within the SIC
 *
 */
BOOL PidlToSicIndex (
    IShellFolder * sh,
    LPCITEMIDLIST pidl,
    BOOL bBigIcon,
    UINT uFlags,
    int * pIndex)
{
    CComPtr<IExtractIconW>        ei;
    WCHAR        szIconFile[MAX_PATH];    /* file containing the icon */
    INT        iSourceIndex;        /* index or resID(negated) in this file */
    BOOL        ret = FALSE;
    UINT        dwFlags = 0;

    TRACE("sf=%p pidl=%p %s\n", sh, pidl, bBigIcon?"Big":"Small");

    *pIndex = INVALID_INDEX;

    if (!sic_hdpa)
        SIC_Initialize();

    /* Like Windows, ask the folder first: IShellIcon answers without an extractor */
    CComPtr<IShellIcon> psi;
    if (SUCCEEDED(sh->QueryInterface(IID_PPV_ARG(IShellIcon, &psi))) &&
        psi->GetIconOf(pidl, uFlags, pIndex) == S_OK)
    {
        return TRUE;
    }
    *pIndex = INVALID_INDEX;

    if (SUCCEEDED (sh->GetUIObjectOf(0, 1, &pidl, IID_NULL_PPV_ARG(IExtractIconW, &ei))))
    {
      if (SUCCEEDED(ei->GetIconLocation(uFlags &~ GIL_FORSHORTCUT, szIconFile, MAX_PATH, &iSourceIndex, &dwFlags)))
      {
        if ((dwFlags & GIL_NOTFILENAME) && szIconFile[0] == L'*' && !szIconFile[1])
            *pIndex = SIC_GetIconIndexForListIndex(iSourceIndex, uFlags);
        else
            *pIndex = SIC_GetIconIndex(szIconFile, iSourceIndex, uFlags);
        ret = TRUE;

        /* The icon could not be extracted (e.g. an executable without icons):
         * use the extractor's default icon, as Windows does */
        if (*pIndex == INVALID_INDEX &&
            ei->GetIconLocation((uFlags & ~GIL_FORSHORTCUT) | GIL_DEFAULTICON, szIconFile, MAX_PATH, &iSourceIndex, &dwFlags) == S_OK)
        {
            *pIndex = SIC_GetIconIndex(szIconFile, iSourceIndex, uFlags);
        }
      }
    }

    if (INVALID_INDEX == *pIndex)    /* default icon when failed */
    {
      if (0 == (uFlags & GIL_FORSHORTCUT))
      {
        *pIndex = 0;
      }
      else
      {
        INT iShortcutDefaultIndex = SIC_GetIconIndex(swShell32Name, 0, GIL_FORSHORTCUT);
        *pIndex = (INVALID_INDEX != iShortcutDefaultIndex ? iShortcutDefaultIndex : 0);
      }
    }

    return ret;

}

/*************************************************************************
 * SHMapPIDLToSystemImageListIndex    [SHELL32.77]
 *
 * PARAMETERS
 *    sh    [IN]        pointer to an instance of IShellFolder
 *    pidl    [IN]
 *    pIndex    [OUT][OPTIONAL]    SIC index for big icon
 *
 */
int WINAPI SHMapPIDLToSystemImageListIndex(
    IShellFolder *sh,
    LPCITEMIDLIST pidl,
    int *pIndex)
{
    int Index;
    UINT uGilFlags = 0;

    TRACE("(SF=%p,pidl=%p,%p)\n",sh,pidl,pIndex);
    pdump(pidl);

    if (SHELL_IsShortcut(pidl))
        uGilFlags |= GIL_FORSHORTCUT;

    if (pIndex)
        if (!PidlToSicIndex ( sh, pidl, 1, uGilFlags, pIndex))
            *pIndex = -1;

    if (!PidlToSicIndex ( sh, pidl, 0, uGilFlags, &Index))
        return -1;

    return Index;
}

/* The scheduler task SHMapIDListToImageListIndexAsync adds */
static const GUID TOID_ShellGetIconTask =
    { 0xb3378dde, 0x7dca, 0x4259, { 0xb1, 0x36, 0x43, 0xd4, 0x64, 0x00, 0x91, 0x52 } };

/* The system image list index of pidl's icon when it costs no reading of
 * files: what IShellIcon answers, or an icon the cache already holds.
 * E_PENDING when it has to be extracted. */
static HRESULT
SHELL_MapIDListCached(IShellFolder *psf, LPCITEMIDLIST pidl, UINT uFlags, int *pIndex)
{
    CComPtr<IShellIcon> psi;
    CComPtr<IExtractIconW> pei;
    WCHAR szIconFile[MAX_PATH];
    INT iSourceIndex;
    UINT dwFlags = 0;
    HRESULT hr;

    *pIndex = INVALID_INDEX;
    if (SUCCEEDED(psf->QueryInterface(IID_PPV_ARG(IShellIcon, &psi))))
    {
        hr = psi->GetIconOf(pidl, uFlags | GIL_ASYNC, pIndex);
        if (hr == S_OK && *pIndex != INVALID_INDEX)
            return S_OK;
        *pIndex = INVALID_INDEX;
        /* Only the extractor knows it */
        if (hr == E_PENDING)
            return E_PENDING;
    }

    hr = psf->GetUIObjectOf(NULL, 1, &pidl, IID_NULL_PPV_ARG(IExtractIconW, &pei));
    if (FAILED(hr))
        return E_PENDING;
    /* GIL_ASYNC: an extractor that would have to read the item says E_PENDING */
    hr = pei->GetIconLocation((uFlags & ~GIL_FORSHORTCUT) | GIL_ASYNC, szIconFile, _countof(szIconFile),
                              &iSourceIndex, &dwFlags);
    if (hr != S_OK)
        return E_PENDING;
    if ((dwFlags & GIL_NOTFILENAME) && szIconFile[0] == L'*' && !szIconFile[1])
    {
        if (!(uFlags & GIL_FORSHORTCUT))
        {
            *pIndex = iSourceIndex;
            return S_OK;
        }
        *pIndex = SIC_LookupIconIndex(L"*", iSourceIndex, uFlags);
    }
    else
    {
        *pIndex = SIC_LookupIconIndex(szIconFile, iSourceIndex, uFlags);
    }
    return (*pIndex != INVALID_INDEX) ? S_OK : E_PENDING;
}

/* Finds an icon on the scheduler's thread, then reports it */
class CGetIconTask :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IRunnableTask
{
    CComPtr<IShellFolder> m_psf;
    LPITEMIDLIST m_pidl;
    UINT m_uFlags;
    BOOL m_bOpenIcon;
    PFNASYNCICONTASKBALLBACK m_pfn;
    void *m_pvData;
    void *m_pvHint;
    LONG m_State;

public:
    CGetIconTask() : m_pidl(NULL), m_uFlags(0), m_bOpenIcon(FALSE), m_pfn(NULL), m_pvData(NULL),
                     m_pvHint(NULL), m_State(IRTIR_TASK_NOT_RUNNING)
    {
    }

    ~CGetIconTask()
    {
        ILFree(m_pidl);
    }

    HRESULT Initialize(IShellFolder *psf, LPCITEMIDLIST pidl, UINT uFlags, BOOL bOpenIcon,
                       PFNASYNCICONTASKBALLBACK pfn, void *pvData, void *pvHint)
    {
        m_pidl = ILClone(pidl);
        if (!m_pidl)
            return E_OUTOFMEMORY;
        m_psf = psf;
        m_uFlags = uFlags;
        m_bOpenIcon = bOpenIcon;
        m_pfn = pfn;
        m_pvData = pvData;
        m_pvHint = pvHint;
        return S_OK;
    }

    // *** IRunnableTask methods ***
    STDMETHOD(Run)() override
    {
        INT iIndex = INVALID_INDEX, iOpenIndex = INVALID_INDEX;

        if (InterlockedCompareExchange(&m_State, IRTIR_TASK_RUNNING, IRTIR_TASK_NOT_RUNNING) !=
            IRTIR_TASK_NOT_RUNNING)
        {
            return E_FAIL;
        }
        if (!PidlToSicIndex(m_psf, m_pidl, FALSE, m_uFlags, &iIndex))
            iIndex = INVALID_INDEX;
        if (m_bOpenIcon && !PidlToSicIndex(m_psf, m_pidl, FALSE, m_uFlags | GIL_OPENICON, &iOpenIndex))
            iOpenIndex = INVALID_INDEX;
        m_pfn(m_pidl, m_pvData, m_pvHint, iIndex, iOpenIndex);
        InterlockedExchange(&m_State, IRTIR_TASK_FINISHED);
        return S_OK;
    }

    STDMETHOD(Kill)(BOOL fWait) override
    {
        /* Not started yet: it never reports */
        InterlockedCompareExchange(&m_State, IRTIR_TASK_FINISHED, IRTIR_TASK_NOT_RUNNING);
        return S_OK;
    }

    STDMETHOD(Suspend)() override
    {
        return E_NOTIMPL;
    }

    STDMETHOD(Resume)() override
    {
        return E_NOTIMPL;
    }

    STDMETHOD_(ULONG, IsRunning)() override
    {
        return m_State;
    }

    DECLARE_NOT_AGGREGATABLE(CGetIconTask)
    DECLARE_PROTECT_FINAL_CONSTRUCT()

    BEGIN_COM_MAP(CGetIconTask)
        COM_INTERFACE_ENTRY_IID(IID_IRunnableTask, IRunnableTask)
    END_COM_MAP()
};

/*************************************************************************
 * SHMapIDListToImageListIndexAsync  [SHELL32.148]
 *
 * The system image list indexes of pidl's icon (and open icon): S_OK with
 * them when they are known without reading the item, otherwise E_PENDING:
 * a task added to pts finds them and calls pfn with them.  Without pts or
 * pfn, E_FAIL then.
 */
EXTERN_C HRESULT WINAPI SHMapIDListToImageListIndexAsync(IShellTaskScheduler *pts, IShellFolder *psf,
                                                LPCITEMIDLIST pidl, UINT flags,
                                                PFNASYNCICONTASKBALLBACK pfn, void *pvData, void *pvHint,
                                                int *piIndex, int *piIndexSel)
{
    CComObject<CGetIconTask> *pTask;
    CComPtr<IRunnableTask> pRunnable;
    INT iIndex, iIndexSel;
    HRESULT hr, hrSel = S_OK;

    TRACE("(%p, %p, %p, 0x%08x, %p, %p, %p, %p, %p)\n",
          pts, psf, pidl, flags, pfn, pvData, pvHint, piIndex, piIndexSel);

    if (!psf || !pidl)
        return E_INVALIDARG;

    if (SHELL_IsShortcut(pidl))
        flags |= GIL_FORSHORTCUT;

    hr = SHELL_MapIDListCached(psf, pidl, flags, &iIndex);
    if (piIndex)
        *piIndex = iIndex;
    if (piIndexSel)
    {
        hrSel = SHELL_MapIDListCached(psf, pidl, flags | GIL_OPENICON, &iIndexSel);
        *piIndexSel = iIndexSel;
    }
    if (hr == S_OK && hrSel == S_OK)
        return S_OK;

    if (!pts || !pfn)
        return E_FAIL;

    hr = CComObject<CGetIconTask>::CreateInstance(&pTask);
    if (FAILED(hr))
        return hr;
    pRunnable = pTask;
    hr = pTask->Initialize(psf, pidl, flags, piIndexSel != NULL, pfn, pvData, pvHint);
    if (SUCCEEDED(hr))
        hr = pts->AddTask(pRunnable, TOID_ShellGetIconTask, 0, ITSAT_DEFAULT_PRIORITY);
    return SUCCEEDED(hr) ? E_PENDING : hr;
}

/*************************************************************************
 * Shell_GetCachedImageIndex        [SHELL32.72]
 *
 */
INT WINAPI Shell_GetCachedImageIndexA(LPCSTR szPath, INT nIndex, UINT bSimulateDoc)
{
    INT ret, len;
    LPWSTR szTemp;

    WARN("(%s,%08x,%08x) semi-stub.\n",debugstr_a(szPath), nIndex, bSimulateDoc);

    len = MultiByteToWideChar( CP_ACP, 0, szPath, -1, NULL, 0 );
    szTemp = (LPWSTR)HeapAlloc( GetProcessHeap(), 0, len * sizeof(WCHAR) );
    MultiByteToWideChar( CP_ACP, 0, szPath, -1, szTemp, len );

    ret = SIC_GetIconIndex( szTemp, nIndex, 0 );

    HeapFree( GetProcessHeap(), 0, szTemp );

    return ret;
}

EXTERN_C INT WINAPI Shell_GetCachedImageIndexW(LPCWSTR szPath, INT nIndex, UINT bSimulateDoc)
{
    WARN("(%s,%08x,%08x) semi-stub.\n",debugstr_w(szPath), nIndex, bSimulateDoc);

    return SIC_GetIconIndex(szPath, nIndex, 0);
}

EXTERN_C INT WINAPI Shell_GetCachedImageIndexAW(LPCVOID szPath, INT nIndex, BOOL bSimulateDoc)
{    if( SHELL_OsIsUnicode())
      return Shell_GetCachedImageIndexW((LPCWSTR)szPath, nIndex, bSimulateDoc);
    return Shell_GetCachedImageIndexA((LPCSTR)szPath, nIndex, bSimulateDoc);
}

EXTERN_C INT WINAPI Shell_GetCachedImageIndex(LPCWSTR szPath, INT nIndex, UINT bSimulateDoc)
{
    return Shell_GetCachedImageIndexAW(szPath, nIndex, bSimulateDoc);
}

/*************************************************************************
 * ExtractIconExW            [SHELL32.@]
 * RETURNS
 *  0 no icon found (or the file is not valid)
 *  or number of icons extracted
 */
UINT WINAPI ExtractIconExW(LPCWSTR lpszFile, INT nIconIndex, HICON * phiconLarge, HICON * phiconSmall, UINT nIcons)
{
    UINT ret = 0;

    /* get entry point of undocumented function PrivateExtractIconExW() in user32 */
#if defined(__CYGWIN__) || defined (__MINGW32__) || defined(_MSC_VER)
    static UINT (WINAPI*PrivateExtractIconExW)(LPCWSTR,int,HICON*,HICON*,UINT) = NULL;

    if (!PrivateExtractIconExW) {
        HMODULE hUser32 = GetModuleHandleA("user32");
        PrivateExtractIconExW = (UINT(WINAPI*)(LPCWSTR,int,HICON*,HICON*,UINT)) GetProcAddress(hUser32, "PrivateExtractIconExW");

        if (!PrivateExtractIconExW)
        return ret;
    }
#endif

    TRACE("%s %i %p %p %i\n", debugstr_w(lpszFile), nIconIndex, phiconLarge, phiconSmall, nIcons);
    ret = PrivateExtractIconExW(lpszFile, nIconIndex, phiconLarge, phiconSmall, nIcons);

    /* PrivateExtractIconExW() may return -1 if the provided file is not a valid PE image file or the said
     * file couldn't be found. The behaviour is correct although ExtractIconExW() only returns the successfully
     * extracted icons from a file. In such scenario, simply return 0.
    */
    if (ret == 0xFFFFFFFF)
    {
        WARN("Invalid file or couldn't be found - %s\n", debugstr_w(lpszFile));
        ret = 0;
    }

    return ret;
}

/*************************************************************************
 * ExtractIconExA            [SHELL32.@]
 */
UINT WINAPI ExtractIconExA(LPCSTR lpszFile, INT nIconIndex, HICON * phiconLarge, HICON * phiconSmall, UINT nIcons)
{
    UINT ret = 0;
    INT len = MultiByteToWideChar(CP_ACP, 0, lpszFile, -1, NULL, 0);
    LPWSTR lpwstrFile = (LPWSTR)HeapAlloc(GetProcessHeap(), 0, len * sizeof(WCHAR));

    TRACE("%s %i %p %p %i\n", lpszFile, nIconIndex, phiconLarge, phiconSmall, nIcons);

    if (lpwstrFile)
    {
        MultiByteToWideChar(CP_ACP, 0, lpszFile, -1, lpwstrFile, len);
        ret = ExtractIconExW(lpwstrFile, nIconIndex, phiconLarge, phiconSmall, nIcons);
        HeapFree(GetProcessHeap(), 0, lpwstrFile);
    }
    return ret;
}

/*************************************************************************
 *                ExtractAssociatedIconA (SHELL32.@)
 *
 * Return icon for given file (either from file itself or from associated
 * executable) and patch parameters if needed.
 */
HICON WINAPI ExtractAssociatedIconA(HINSTANCE hInst, LPSTR lpIconPath, LPWORD lpiIcon)
{
    HICON hIcon = NULL;
    INT len = MultiByteToWideChar(CP_ACP, 0, lpIconPath, -1, NULL, 0);
    /* Note that we need to allocate MAX_PATH, since we are supposed to fill
     * the correct executable if there is no icon in lpIconPath directly.
     * lpIconPath itself is supposed to be large enough, so make sure lpIconPathW
     * is large enough too. Yes, I am puking too.
     */
    LPWSTR lpIconPathW = (LPWSTR)HeapAlloc(GetProcessHeap(), 0, MAX_PATH * sizeof(WCHAR));

    TRACE("%p %s %p\n", hInst, debugstr_a(lpIconPath), lpiIcon);

    if (lpIconPathW)
    {
        MultiByteToWideChar(CP_ACP, 0, lpIconPath, -1, lpIconPathW, len);
        hIcon = ExtractAssociatedIconW(hInst, lpIconPathW, lpiIcon);
        WideCharToMultiByte(CP_ACP, 0, lpIconPathW, -1, lpIconPath, MAX_PATH , NULL, NULL);
        HeapFree(GetProcessHeap(), 0, lpIconPathW);
    }
    return hIcon;
}

/*************************************************************************
 *                ExtractAssociatedIconW (SHELL32.@)
 *
 * Return icon for given file (either from file itself or from associated
 * executable) and patch parameters if needed.
 */
HICON WINAPI ExtractAssociatedIconW(HINSTANCE hInst, LPWSTR lpIconPath, LPWORD lpiIcon)
{
    HICON hIcon = NULL;
    WORD wDummyIcon = 0;

    TRACE("%p %s %p\n", hInst, debugstr_w(lpIconPath), lpiIcon);

    if(lpiIcon == NULL)
        lpiIcon = &wDummyIcon;

    hIcon = ExtractIconW(hInst, lpIconPath, *lpiIcon);

    if( hIcon < (HICON)2 )
    { if( hIcon == (HICON)1 ) /* no icons found in given file */
      { WCHAR tempPath[MAX_PATH];
        HINSTANCE uRet = FindExecutableW(lpIconPath,NULL,tempPath);

        if( uRet > (HINSTANCE)32 && tempPath[0] )
        { wcscpy(lpIconPath,tempPath);
          hIcon = ExtractIconW(hInst, lpIconPath, *lpiIcon);
          if( hIcon > (HICON)2 )
            return hIcon;
        }
      }

      /* Fall back to an icon of our own: the program icon when we found an
         executable without icons, the generic file icon when we found nothing.
         The icon comes from shell32, not from the caller's module. An empty
         path stays empty. */
      WORD wIconId = (hIcon == (HICON)1) ? IDI_SHELL_EXE : IDI_SHELL_FILE;

      if (*lpIconPath)
      {
        if (!GetModuleFileNameW(shell32_hInstance, lpIconPath, MAX_PATH))
          return NULL;
        *lpiIcon = wIconId;
      }
      hIcon = LoadIconW(shell32_hInstance, MAKEINTRESOURCEW(wIconId));
    }
    return hIcon;
}

/*************************************************************************
 *                ExtractAssociatedIconExW (SHELL32.@)
 *
 * Return icon for given file (either from file itself or from associated
 * executable) and patch parameters if needed.
 */
EXTERN_C HICON WINAPI ExtractAssociatedIconExW(HINSTANCE hInst, LPWSTR lpIconPath, LPWORD lpiIconIdx, LPWORD lpiIconId)
{
  FIXME("%p %s %p %p): stub\n", hInst, debugstr_w(lpIconPath), lpiIconIdx, lpiIconId);
  return 0;
}

/*************************************************************************
 *                ExtractAssociatedIconExA (SHELL32.@)
 *
 * Return icon for given file (either from file itself or from associated
 * executable) and patch parameters if needed.
 */
EXTERN_C HICON WINAPI ExtractAssociatedIconExA(HINSTANCE hInst, LPSTR lpIconPath, LPWORD lpiIconIdx, LPWORD lpiIconId)
{
  HICON ret;
  INT len = MultiByteToWideChar( CP_ACP, 0, lpIconPath, -1, NULL, 0 );
  LPWSTR lpwstrFile = (LPWSTR)HeapAlloc( GetProcessHeap(), 0, len * sizeof(WCHAR) );

  TRACE("%p %s %p %p)\n", hInst, lpIconPath, lpiIconIdx, lpiIconId);

  MultiByteToWideChar( CP_ACP, 0, lpIconPath, -1, lpwstrFile, len );
  ret = ExtractAssociatedIconExW(hInst, lpwstrFile, lpiIconIdx, lpiIconId);
  HeapFree(GetProcessHeap(), 0, lpwstrFile);
  return ret;
}


/****************************************************************************
 * SHDefExtractIconW        [SHELL32.@]
 */
HRESULT WINAPI SHDefExtractIconW(LPCWSTR pszIconFile, int iIndex, UINT uFlags,
                                 HICON* phiconLarge, HICON* phiconSmall, UINT nIconSize)
{
    UINT ret;
    HICON hIcons[2] = { NULL, NULL };
    WARN("%s %d 0x%08x %p %p %d, semi-stub\n", debugstr_w(pszIconFile), iIndex, uFlags, phiconLarge, phiconSmall, nIconSize);

    if (!nIconSize)
        nIconSize = MAKELONG(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CXSMICON));

    ret = PrivateExtractIconsW(pszIconFile, iIndex, nIconSize, nIconSize, hIcons, NULL, 2, LR_DEFAULTCOLOR);
    /* FIXME: deal with uFlags parameter which contains GIL_ flags */
    if (ret == 0xFFFFFFFF)
      return E_FAIL;
    if (ret > 0) {
      if (phiconLarge)
        *phiconLarge = hIcons[0];
      else
        DestroyIcon(hIcons[0]);
      if (phiconSmall)
        *phiconSmall = hIcons[1];
      else
        DestroyIcon(hIcons[1]);
      return S_OK;
    }
    return S_FALSE;
}

/****************************************************************************
 * SHDefExtractIconA        [SHELL32.@]
 */
HRESULT WINAPI SHDefExtractIconA(LPCSTR pszIconFile, int iIndex, UINT uFlags,
                                 HICON* phiconLarge, HICON* phiconSmall, UINT nIconSize)
{
  HRESULT ret;
  INT len = MultiByteToWideChar(CP_ACP, 0, pszIconFile, -1, NULL, 0);
  LPWSTR lpwstrFile = (LPWSTR)HeapAlloc(GetProcessHeap(), 0, len * sizeof(WCHAR));

  TRACE("%s %d 0x%08x %p %p %d\n", pszIconFile, iIndex, uFlags, phiconLarge, phiconSmall, nIconSize);

  MultiByteToWideChar(CP_ACP, 0, pszIconFile, -1, lpwstrFile, len);
  ret = SHDefExtractIconW(lpwstrFile, iIndex, uFlags, phiconLarge, phiconSmall, nIconSize);
  HeapFree(GetProcessHeap(), 0, lpwstrFile);
  return ret;
}

/****************************************************************************
 * SHGetIconOverlayIndexA    [SHELL32.@]
 *
 * Returns the index of the overlay icon in the system image list.
 */
EXTERN_C INT WINAPI SHGetIconOverlayIndexA(LPCSTR pszIconPath, INT iIconIndex)
{
  FIXME("%s, %d\n", debugstr_a(pszIconPath), iIconIndex);

  return -1;
}

/****************************************************************************
 * SHGetIconOverlayIndexW    [SHELL32.@]
 *
 * Returns the index of the overlay icon in the system image list.
 */
EXTERN_C INT WINAPI SHGetIconOverlayIndexW(LPCWSTR pszIconPath, INT iIconIndex)
{
  FIXME("%s, %d\n", debugstr_w(pszIconPath), iIconIndex);

  return -1;
}

/****************************************************************************
 * SHGetStockIconInfo [SHELL32.@]
 *
 * Receive information for builtin icons
 *
 * PARAMS
 *  id      [I]  selected icon-id to get information for
 *  flags   [I]  selects the information to receive
 *  sii     [IO] SHSTOCKICONINFO structure to fill
 *
 * RETURNS
 *  Success: S_OK
 *  Failure: A HRESULT failure code
 *
 */
/* Stock icons past the first ones, which share the order of the shell32 icons */
static const struct
{
    SHSTOCKICONID id;
    WORD resource;
} stock_icon_resources[] =
{
    { SIID_PRINTERNET,           IDI_SHELL_NET_PRINTER },
    { SIID_SERVERSHARE,          IDI_SHELL_SHARED_FOLDER },
    { SIID_PRINTERFAX,           IDI_SHELL_FAX },
    { SIID_PRINTERFAXNET,        IDI_SHELL_NET_FAX },
    { SIID_PRINTERFILE,          IDI_SHELL_FILE_PRINTER },
    { SIID_STACK,                IDI_SHELL_FILES },
    { SIID_MEDIASVCD,            IDI_SHELL_CD },
    { SIID_STUFFEDFOLDER,        IDI_SHELL_FOLDER },
    { SIID_DRIVEUNKNOWN,         IDI_SHELL_NO_DRIVE },
    { SIID_DRIVEDVD,             IDI_SHELL_DVD_DRIVE },
    { SIID_MEDIADVD,             IDI_SHELL_DVD_ROM },
    { SIID_MEDIADVDRAM,          IDI_SHELL_DVD_RAM },
    { SIID_MEDIADVDRW,           IDI_SHELL_DVDRW_ROM },
    { SIID_MEDIADVDR,            IDI_SHELL_DVDR_ROM },
    { SIID_MEDIADVDROM,          IDI_SHELL_DVD_ROM1 },
    { SIID_MEDIACDAUDIOPLUS,     IDI_SHELL_CD_MUSIC2 },
    { SIID_MEDIACDRW,            IDI_SHELL_CDRW },
    { SIID_MEDIACDR,             IDI_SHELL_CDR },
    { SIID_MEDIACDBURN,          IDI_SHELL_CD_EDIT },
    { SIID_MEDIABLANKCD,         IDI_SHELL_CD },
    { SIID_MEDIACDROM,           IDI_SHELL_CD_ROM },
    { SIID_AUDIOFILES,           IDI_SHELL_MUSIC_FILE },
    { SIID_IMAGEFILES,           IDI_SHELL_PICTURE_FILE },
    { SIID_VIDEOFILES,           IDI_SHELL_MOVIE_FILE },
    { SIID_MIXEDFILES,           IDI_SHELL_MULTIMEDIA_FILE },
    { SIID_FOLDERBACK,           IDI_SHELL_FOLDER },
    { SIID_FOLDERFRONT,          IDI_SHELL_FOLDER_OPEN },
    { SIID_SHIELD,               IDI_SHELL_SECURITY },
    { SIID_WARNING,              IDI_SHELL_CONFIRM_DELETE },
    { SIID_INFO,                 IDI_SHELL_IDEA },
    { SIID_ERROR,                IDI_SHELL_NO },
    { SIID_KEY,                  IDI_SHELL_LOCKED },
    { SIID_SOFTWARE,             IDI_SHELL_ADD_REM_PROGRAMS },
    { SIID_RENAME,               IDI_SHELL_RENAME },
    { SIID_DELETE,               IDI_SHELL_DELETE_PERMANENTLY },
    { SIID_MEDIAAUDIODVD,        IDI_SHELL_DVD_ROM },
    { SIID_MEDIAMOVIEDVD,        IDI_SHELL_DVD_ROM },
    { SIID_MEDIAENHANCEDCD,      IDI_SHELL_CD_MUSIC2 },
    { SIID_MEDIAENHANCEDDVD,     IDI_SHELL_DVD_ROM },
    { SIID_MEDIAHDDVD,           IDI_SHELL_DVD_ROM },
    { SIID_MEDIABLUERAY,         IDI_SHELL_DVD_ROM },
    { SIID_MEDIAVCD,             IDI_SHELL_CD },
    { SIID_MEDIADVDPLUSR,        IDI_SHELL_DVDR_ROM },
    { SIID_MEDIADVDPLUSRW,       IDI_SHELL_DVDRW_ROM },
    { SIID_DESKTOPPC,            IDI_SHELL_COMPUTER_DESKTOP },
    { SIID_MOBILEPC,             IDI_SHELL_MY_COMPUTER },
    { SIID_USERS,                IDI_SHELL_USERS },
    { SIID_MEDIASMARTMEDIA,      IDI_SHELL_SMART_MEDIA },
    { SIID_MEDIACOMPACTFLASH,    IDI_SHELL_COMPACT_FLASH },
    { SIID_DEVICECELLPHONE,      IDI_SHELL_PHONE },
    { SIID_DEVICECAMERA,         IDI_SHELL_CAMERA1 },
    { SIID_DEVICEVIDEOCAMERA,    IDI_SHELL_CAMCORDER },
    { SIID_DEVICEAUDIOPLAYER,    IDI_SHELL_MP3_PLAYER },
    { SIID_NETWORKCONNECT,       IDI_SHELL_NETWORK_CONNECTIONS },
    { SIID_INTERNET,             IDI_SHELL_WEB_BROWSER },
    { SIID_SETTINGS,             IDI_SHELL_SYSTEM_GEAR },
    { SIID_DRIVEHDDVD,           IDI_SHELL_DVD_DRIVE },
    { SIID_DRIVEBD,              IDI_SHELL_DVD_DRIVE },
    { SIID_MEDIAHDDVDROM,        IDI_SHELL_DVD_ROM },
    { SIID_MEDIAHDDVDR,          IDI_SHELL_DVDR_ROM },
    { SIID_MEDIAHDDVDRAM,        IDI_SHELL_DVD_RAM },
    { SIID_MEDIABDROM,           IDI_SHELL_DVD_ROM },
    { SIID_MEDIABDR,             IDI_SHELL_DVDR_ROM },
    { SIID_MEDIABDRE,            IDI_SHELL_DVDRW_ROM },
    { SIID_CLUSTEREDDRIVE,       IDI_SHELL_DRIVE },
};

static WORD SIC_StockIconResource(SHSTOCKICONID id)
{
    UINT i;

    for (i = 0; i < _countof(stock_icon_resources); i++)
    {
        if (stock_icon_resources[i].id == id)
            return stock_icon_resources[i].resource;
    }

    /* The first stock icons are the shell32 icons in their order */
    if (id < SIID_PRINTERNET)
        return (WORD)(id + IDI_SHELL_FILE);

    return IDI_SHELL_FILE;
}

EXTERN_C HRESULT WINAPI SHGetStockIconInfo(SHSTOCKICONID id, UINT flags, SHSTOCKICONINFO *sii)
{
    HMODULE hShell32;
    WORD resource;
    INT cx, cy;

    TRACE("(%d, 0x%x, %p)\n", id, flags, sii);

    if (!sii || sii->cbSize != sizeof(SHSTOCKICONINFO))
        return E_INVALIDARG;

    if (id < 0 || id >= SIID_MAX_ICONS)
    {
        sii->hIcon = NULL;
        sii->iSysImageIndex = -1;
        sii->iIcon = -1;
        return E_INVALIDARG;
    }

    if (flags & (SHGFI_LINKOVERLAY | SHGFI_SELECTED))
        FIXME("flags 0x%x not implemented\n", flags & (SHGFI_LINKOVERLAY | SHGFI_SELECTED));

    resource = SIC_StockIconResource(id);
    GetSystemDirectoryW(sii->szPath, MAX_PATH);
    PathAppendW(sii->szPath, L"shell32.dll");
    sii->iIcon = -(INT)resource;

    sii->iSysImageIndex = -1;
    if (flags & SHGFI_SYSICONINDEX)
        sii->iSysImageIndex = SIC_GetIconIndex(sii->szPath, sii->iIcon, 0);

    sii->hIcon = NULL;
    if (flags & SHGSI_ICON)
    {
        if (flags & SHGSI_SMALLICON)
        {
            cx = GetSystemMetrics(SM_CXSMICON);
            cy = GetSystemMetrics(SM_CYSMICON);
        }
        else
        {
            cx = GetSystemMetrics(SM_CXICON);
            cy = GetSystemMetrics(SM_CYICON);
        }

        hShell32 = GetModuleHandleW(L"shell32.dll");
        sii->hIcon = (HICON)LoadImageW(hShell32, MAKEINTRESOURCEW(resource), IMAGE_ICON, cx, cy, 0);
        if (!sii->hIcon)
            return HRESULT_FROM_WIN32(GetLastError());
    }

    TRACE("%3d: returning %s (%d)\n", id, debugstr_w(sii->szPath), sii->iIcon);

    return S_OK;
}
