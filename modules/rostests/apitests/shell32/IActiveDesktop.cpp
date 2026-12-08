/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests for IActiveDesktop
 */

/* IActiveDesktop is declared only when wininet.h comes before shlobj.h */
#include <ntstatus.h>
#define WIN32_NO_STATUS
#include <apitest.h>
#include <windows.h>
#include <wininet.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <atlbase.h>
#include <shellutils.h>
#include <strsafe.h>

#ifndef WPSTYLE_KEEPASPECT
#define WPSTYLE_KEEPASPECT  3
#define WPSTYLE_CROPTOFIT   4
#endif
#ifndef WPSTYLE_SPAN
#define WPSTYLE_SPAN        5
#endif
#ifndef AD_GETWP_LAST_APPLIED
#define AD_GETWP_BMP            0
#define AD_GETWP_IMAGE          1
#define AD_GETWP_LAST_APPLIED   2
#endif

#define REGSTR_DESKTOP L"Control Panel\\Desktop"
#define REGSTR_COMPS   L"Software\\Microsoft\\Internet Explorer\\Desktop\\Components"

/* Windows 8 and later only keep the wallpaper part of the interface */
static BOOL g_bComponents;

static void GetCplString(PCWSTR pszValue, PWSTR pszOut, DWORD cchOut)
{
    DWORD cb = cchOut * sizeof(WCHAR);
    pszOut[0] = UNICODE_NULL;
    SHGetValueW(HKEY_CURRENT_USER, REGSTR_DESKTOP, pszValue, NULL, pszOut, &cb);
}

static void SetCplString(PCWSTR pszValue, PCWSTR pszData)
{
    if (pszData)
        SHSetValueW(HKEY_CURRENT_USER, REGSTR_DESKTOP, pszValue, REG_SZ, pszData, (lstrlenW(pszData) + 1) * sizeof(WCHAR));
    else
        SHDeleteValueW(HKEY_CURRENT_USER, REGSTR_DESKTOP, pszValue);
}

static HRESULT CreateActiveDesktop(IActiveDesktop **ppad)
{
    return CoCreateInstance(CLSID_ActiveDesktop, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IActiveDesktop, ppad));
}

static DWORD ReadStyle(PCWSTR pszTile, PCWSTR pszStyle)
{
    CComPtr<IActiveDesktop> pad;
    WALLPAPEROPT wpo = { sizeof(wpo), 0xdeadbeef };

    SetCplString(L"TileWallpaper", pszTile);
    SetCplString(L"WallpaperStyle", pszStyle);
    if (FAILED(CreateActiveDesktop(&pad)))
        return 0xdeadbeef;
    if (FAILED(pad->GetWallpaperOptions(&wpo, 0)))
        return 0xdeadbeef;
    return wpo.dwStyle;
}

static void Test_WallpaperOptions(void)
{
    CComPtr<IActiveDesktop> pad;
    WALLPAPEROPT wpo;
    WCHAR szTile[16], szStyle[16];
    HRESULT hr;

    hr = CreateActiveDesktop(&pad);
    ok_hr(hr, S_OK);
    if (FAILED(hr))
        return;

    /* dwSize is validated */
    wpo.dwSize = 0;
    ok_hr(pad->GetWallpaperOptions(&wpo, 0), E_INVALIDARG);
    wpo.dwSize = sizeof(wpo) + 1;
    ok_hr(pad->GetWallpaperOptions(&wpo, 0), E_INVALIDARG);
    ok_hr(pad->SetWallpaperOptions(&wpo, 0), E_INVALIDARG);
    ok_hr(pad->GetWallpaperOptions(NULL, 0), E_INVALIDARG);
    ok_hr(pad->SetWallpaperOptions(NULL, 0), E_INVALIDARG);

    /* The registry is read back as the window manager understands it */
    ok_long(ReadStyle(L"0", L"0"), WPSTYLE_CENTER);
    ok_long(ReadStyle(L"1", L"0"), WPSTYLE_TILE);
    ok_long(ReadStyle(L"0", L"2"), WPSTYLE_STRETCH);
    ok_long(ReadStyle(L"0", L"6"), WPSTYLE_KEEPASPECT);
    ok_long(ReadStyle(L"0", L"10"), WPSTYLE_CROPTOFIT);
    ok_long(ReadStyle(L"0", L"22"), WPSTYLE_SPAN);
    ok_long(ReadStyle(L"0", L"3"), WPSTYLE_STRETCH);
    ok_long(ReadStyle(L"0", L"15"), WPSTYLE_CROPTOFIT);
    ok_long(ReadStyle(L"0", L"9"), WPSTYLE_KEEPASPECT);
    ok_long(ReadStyle(L"0", L"02"), WPSTYLE_STRETCH);
    ok_long(ReadStyle(L"0", L" 2"), WPSTYLE_CENTER);
    ok_long(ReadStyle(L"2", L"2"), WPSTYLE_TILE);
    ok_long(ReadStyle(L"00", L"2"), WPSTYLE_STRETCH);
    ok_long(ReadStyle(L"0", NULL), WPSTYLE_CROPTOFIT);
    ok_long(ReadStyle(NULL, L"2"), WPSTYLE_TILE);

    /* Setting is buffered until ApplyChanges(AD_APPLY_SAVE) */
    SetCplString(L"TileWallpaper", L"0");
    SetCplString(L"WallpaperStyle", L"0");
    wpo.dwSize = sizeof(wpo);
    wpo.dwStyle = WPSTYLE_STRETCH;
    ok_hr(pad->SetWallpaperOptions(&wpo, 0), S_OK);
    wpo.dwStyle = 0xdeadbeef;
    ok_hr(pad->GetWallpaperOptions(&wpo, 0), S_OK);
    ok_long(wpo.dwStyle, WPSTYLE_CENTER);

    ok_hr(pad->ApplyChanges(AD_APPLY_SAVE), S_OK);
    GetCplString(L"TileWallpaper", szTile, _countof(szTile));
    GetCplString(L"WallpaperStyle", szStyle, _countof(szStyle));
    ok_wstr(szTile, L"0");
    ok_wstr(szStyle, L"2");
    ok_hr(pad->GetWallpaperOptions(&wpo, 0), S_OK);
    ok_long(wpo.dwStyle, WPSTYLE_STRETCH);

    static const struct { DWORD dwStyle; PCWSTR pszTile, pszStyle; } s_Styles[] =
    {
        { WPSTYLE_CENTER, L"0", L"0" },
        { WPSTYLE_TILE, L"1", L"0" },
        { WPSTYLE_STRETCH, L"0", L"2" },
        { WPSTYLE_KEEPASPECT, L"0", L"6" },
        { WPSTYLE_CROPTOFIT, L"0", L"10" },
        { WPSTYLE_SPAN, L"0", L"22" },
        { 100, L"0", L"10" },
    };
    for (UINT i = 0; i < _countof(s_Styles); ++i)
    {
        wpo.dwStyle = s_Styles[i].dwStyle;
        ok_hr(pad->SetWallpaperOptions(&wpo, 0), S_OK);
        ok_hr(pad->ApplyChanges(AD_APPLY_SAVE), S_OK);
        GetCplString(L"TileWallpaper", szTile, _countof(szTile));
        GetCplString(L"WallpaperStyle", szStyle, _countof(szStyle));
        ok(!wcscmp(szTile, s_Styles[i].pszTile), "style %lu: TileWallpaper '%S'\n", s_Styles[i].dwStyle, szTile);
        ok(!wcscmp(szStyle, s_Styles[i].pszStyle), "style %lu: WallpaperStyle '%S'\n", s_Styles[i].dwStyle, szStyle);
    }
}

static void Test_Wallpaper(void)
{
    CComPtr<IActiveDesktop> pad;
    WCHAR szBuffer[MAX_PATH], szLong[MAX_PATH + 8], szExpected[MAX_PATH];
    HRESULT hr;

    hr = CreateActiveDesktop(&pad);
    ok_hr(hr, S_OK);
    if (FAILED(hr))
        return;

    ok_hr(pad->GetWallpaper(NULL, MAX_PATH, 0), E_INVALIDARG);
    ok_hr(pad->GetWallpaper(szBuffer, 0, 0), E_INVALIDARG);
    ok_hr(pad->GetWallpaper(szBuffer, _countof(szBuffer), 3), E_INVALIDARG);
    ok_hr(pad->SetWallpaper(NULL, 0), E_INVALIDARG);

    /* The new wallpaper is pending, the applied one stays */
    ok_hr(pad->SetWallpaper(L"C:\\nonexistent\\page.htm", 0), S_OK);
    ok_hr(pad->GetWallpaper(szBuffer, _countof(szBuffer), AD_GETWP_BMP), S_OK);
    ok_wstr(szBuffer, L"C:\\nonexistent\\page.htm");
    ok_hr(pad->GetWallpaper(szBuffer, _countof(szBuffer), AD_GETWP_IMAGE), S_OK);
    ok_wstr(szBuffer, L"C:\\nonexistent\\page.htm");

    /* Small buffers get a truncated string */
    ok_hr(pad->GetWallpaper(szBuffer, 8, 0), HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
    ok_wstr(szBuffer, L"C:\\none");

    /* Environment variables are expanded */
    ok_hr(pad->SetWallpaper(L"%SystemRoot%\\x.bmp", 0), S_OK);
    ok_hr(pad->GetWallpaper(szBuffer, _countof(szBuffer), 0), S_OK);
    ExpandEnvironmentStringsW(L"%SystemRoot%\\x.bmp", szExpected, _countof(szExpected));
    ok_wstr(szBuffer, szExpected);

    /* Too long a path clears the pending wallpaper */
    for (UINT i = 0; i < MAX_PATH; ++i)
        szLong[i] = L'a';
    szLong[MAX_PATH] = UNICODE_NULL;
    ok_hr(pad->SetWallpaper(szLong, 0), HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
    ok_hr(pad->GetWallpaper(szBuffer, _countof(szBuffer), 0), S_OK);
    ok_wstr(szBuffer, L"");
    szLong[MAX_PATH - 1] = UNICODE_NULL;
    ok_hr(pad->SetWallpaper(szLong, 0), S_OK);

    /* Pattern */
    ok_hr(pad->GetPattern(NULL, MAX_PATH, 0), E_INVALIDARG);
    ok_hr(pad->GetPattern(szBuffer, 0, 0), E_INVALIDARG);
    ok_hr(pad->SetPattern(NULL, 0), E_INVALIDARG);
    ok_hr(pad->SetPattern(L"0 0 0 0 0 0 0 0", 0), S_OK);
    ok_hr(pad->GetPattern(szBuffer, _countof(szBuffer), 0), S_OK);
    ok_wstr(szBuffer, L"0 0 0 0 0 0 0 0");
    ok_hr(pad->GetPattern(szBuffer, 4, 0), HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
    ok_wstr(szBuffer, L"0 0");
}

static void InitComponent(COMPONENT *pComp, PCWSTR pszSource, int iType)
{
    ZeroMemory(pComp, sizeof(*pComp));
    pComp->dwSize = sizeof(*pComp);
    pComp->iComponentType = iType;
    pComp->fChecked = TRUE;
    pComp->cpPos.dwSize = sizeof(pComp->cpPos);
    pComp->cpPos.iLeft = 100;
    pComp->cpPos.iTop = 50;
    pComp->cpPos.dwWidth = 200;
    pComp->cpPos.dwHeight = 150;
    pComp->cpPos.izIndex = 1001;
    StringCchCopyW(pComp->wszSource, _countof(pComp->wszSource), pszSource);
    StringCchCopyW(pComp->wszSubscribedURL, _countof(pComp->wszSubscribedURL), pszSource);
    StringCchCopyW(pComp->wszFriendlyName, _countof(pComp->wszFriendlyName), L"Test item");
}

static void Test_Components(void)
{
    CComPtr<IActiveDesktop> pad;
    COMPONENT comp, out;
    COMPONENTSOPT co;
    int count = -1, initial = 0;
    HRESULT hr;

    hr = CreateActiveDesktop(&pad);
    ok_hr(hr, S_OK);
    if (FAILED(hr))
        return;

    co.dwSize = sizeof(co);
    hr = pad->GetDesktopItemOptions(&co, 0);
    if (hr == E_NOTIMPL)
    {
        ok(GetNTVersion() >= _WIN32_WINNT_WIN8, "Desktop items are not supported\n");
        return;
    }
    g_bComponents = TRUE;
    ok_hr(hr, S_OK);
    co.dwSize = 0;
    ok_hr(pad->GetDesktopItemOptions(&co, 0), E_INVALIDARG);
    ok_hr(pad->SetDesktopItemOptions(&co, 0), E_INVALIDARG);
    ok_hr(pad->GetDesktopItemOptions(NULL, 0), E_INVALIDARG);

    /* On/off round trip */
    co.dwSize = sizeof(co);
    co.fEnableComponents = TRUE;
    co.fActiveDesktop = TRUE;
    ok_hr(pad->SetDesktopItemOptions(&co, 0), S_OK);
    ZeroMemory(&co, sizeof(co));
    co.dwSize = sizeof(co);
    ok_hr(pad->GetDesktopItemOptions(&co, 0), S_OK);
    ok_int(co.fEnableComponents, TRUE);
    ok_int(co.fActiveDesktop, TRUE);

    ok_hr(pad->GetDesktopItemCount(NULL, 0), E_INVALIDARG);
    ok_hr(pad->GetDesktopItemCount(&initial, 0), S_OK);

    /* Add */
    InitComponent(&comp, L"about:blank#reactos-test-1", COMP_TYPE_WEBSITE);
    ok_hr(pad->AddDesktopItem(NULL, 0), E_INVALIDARG);
    comp.dwSize = 1;
    ok_hr(pad->AddDesktopItem(&comp, 0), E_INVALIDARG);
    comp.dwSize = sizeof(comp);
    ok_hr(pad->AddDesktopItem(&comp, 0), S_OK);
    ok_hr(pad->AddDesktopItem(&comp, 0), E_FAIL); /* Once per source */

    /* An IE4-sized item is accepted too */
    IE4COMPONENT ie4;
    InitComponent(&comp, L"about:blank#reactos-test-2", COMP_TYPE_HTMLDOC);
    CopyMemory(&ie4, &comp, sizeof(ie4));
    ie4.dwSize = sizeof(ie4);
    ie4.cpPos.iLeft = COMPONENT_DEFAULT_LEFT;
    ie4.cpPos.iTop = COMPONENT_DEFAULT_TOP;
    ok_hr(pad->AddDesktopItem((LPCCOMPONENT)&ie4, 0), S_OK);

    ok_hr(pad->GetDesktopItemCount(&count, 0), S_OK);
    ok_int(count, initial + 2);

    /* Get by index */
    ZeroMemory(&out, sizeof(out));
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItem(initial, &out, 0), S_OK);
    ok_wstr(out.wszSource, L"about:blank#reactos-test-1");
    ok_wstr(out.wszFriendlyName, L"Test item");
    ok_int(out.iComponentType, COMP_TYPE_WEBSITE);
    ok_int(out.fChecked, TRUE);
    ok_int(out.cpPos.iLeft, 100);
    ok_int(out.cpPos.iTop, 50);
    ok_long(out.cpPos.dwWidth, 200);
    ok_long(out.cpPos.dwHeight, 150);
    ok_long(out.dwCurItemState, IS_NORMAL);
    ok_hr(pad->GetDesktopItem(count, &out, 0), E_INVALIDARG);
    ok_hr(pad->GetDesktopItem(-1, &out, 0), E_INVALIDARG);
    out.dwSize = 0;
    ok_hr(pad->GetDesktopItem(initial, &out, 0), E_INVALIDARG);

    /* The default position is resolved */
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItem(initial + 1, &out, 0), S_OK);
    ok_wstr(out.wszSource, L"about:blank#reactos-test-2");
    ok(out.cpPos.iLeft != COMPONENT_DEFAULT_LEFT, "iLeft %d\n", out.cpPos.iLeft);
    ok(out.cpPos.iTop != COMPONENT_DEFAULT_TOP, "iTop %d\n", out.cpPos.iTop);
    ok_long(out.dwCurItemState, IS_NORMAL);

    /* By identifier and by source */
    DWORD dwID = out.dwID;
    ZeroMemory(&out, sizeof(out));
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItemByID(dwID, &out, 0), S_OK);
    ok_wstr(out.wszSource, L"about:blank#reactos-test-2");
    ok_hr(pad->GetDesktopItemByID(0xdeadbeef, &out, 0), E_FAIL);
    ZeroMemory(&out, sizeof(out));
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItemBySource(L"ABOUT:BLANK#REACTOS-TEST-1", &out, 0), S_OK);
    ok_wstr(out.wszSource, L"about:blank#reactos-test-1");
    ok_hr(pad->GetDesktopItemBySource(L"about:nothing", &out, 0), E_FAIL);
    ok_hr(pad->GetDesktopItemBySource(NULL, &out, 0), E_INVALIDARG);

    /* Modify picks the item by its source and changes the given elements only */
    InitComponent(&comp, L"about:blank#reactos-test-1", COMP_TYPE_PICTURE);
    comp.fChecked = FALSE;
    comp.cpPos.iLeft = 300;
    StringCchCopyW(comp.wszFriendlyName, _countof(comp.wszFriendlyName), L"Renamed");
    ok_hr(pad->ModifyDesktopItem(&comp, COMP_ELEM_CHECKED | COMP_ELEM_POS_LEFT | COMP_ELEM_FRIENDLYNAME), S_OK);
    ZeroMemory(&out, sizeof(out));
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItemBySource(L"about:blank#reactos-test-1", &out, 0), S_OK);
    ok_int(out.fChecked, FALSE);
    ok_int(out.cpPos.iLeft, 300);
    ok_int(out.cpPos.iTop, 50);
    ok_int(out.iComponentType, COMP_TYPE_WEBSITE);
    ok_wstr(out.wszFriendlyName, L"Renamed");
    InitComponent(&comp, L"about:nothing", COMP_TYPE_WEBSITE);
    ok_hr(pad->ModifyDesktopItem(&comp, COMP_ELEM_CHECKED), E_FAIL);

    /* Persistence: a new instance sees what was saved */
    ok_hr(pad->ApplyChanges(AD_APPLY_SAVE), S_OK);
    {
        CComPtr<IActiveDesktop> pad2;
        ok_hr(CreateActiveDesktop(&pad2), S_OK);
        if (pad2)
        {
            ok_hr(pad2->GetDesktopItemCount(&count, 0), S_OK);
            ok_int(count, initial + 2);
            ZeroMemory(&out, sizeof(out));
            out.dwSize = sizeof(out);
            ok_hr(pad2->GetDesktopItemBySource(L"about:blank#reactos-test-1", &out, 0), S_OK);
            ok_int(out.fChecked, FALSE);
            ok_int(out.cpPos.iLeft, 300);
            ok_wstr(out.wszFriendlyName, L"Renamed");
            ZeroMemory(&co, sizeof(co));
            co.dwSize = sizeof(co);
            ok_hr(pad2->GetDesktopItemOptions(&co, 0), S_OK);
            ok_int(co.fActiveDesktop, TRUE);
        }
    }

    /* The registry layout of Windows */
    {
        WCHAR szKey[64], szSource[MAX_PATH];
        DWORD dwFlags = 0, cb = sizeof(dwFlags), dwVersion = 0;
        COMPPOS pos;
        StringCchPrintfW(szKey, _countof(szKey), REGSTR_COMPS L"\\%d", initial);
        cb = sizeof(szSource);
        ok_long(SHGetValueW(HKEY_CURRENT_USER, szKey, L"Source", NULL, szSource, &cb), ERROR_SUCCESS);
        ok_wstr(szSource, L"about:blank#reactos-test-1");
        cb = sizeof(dwFlags);
        ok_long(SHGetValueW(HKEY_CURRENT_USER, szKey, L"Flags", NULL, &dwFlags, &cb), ERROR_SUCCESS);
        ok_long(dwFlags, COMP_TYPE_WEBSITE);
        cb = sizeof(pos);
        ok_long(SHGetValueW(HKEY_CURRENT_USER, szKey, L"Position", NULL, &pos, &cb), ERROR_SUCCESS);
        ok_long(cb, sizeof(COMPPOS));
        ok_int(pos.iLeft, 300);
        StringCchPrintfW(szKey, _countof(szKey), REGSTR_COMPS L"\\%d", initial + 1);
        cb = sizeof(dwFlags);
        ok_long(SHGetValueW(HKEY_CURRENT_USER, szKey, L"Flags", NULL, &dwFlags, &cb), ERROR_SUCCESS);
        ok_long(dwFlags, COMP_TYPE_HTMLDOC | 0x2000);
        cb = sizeof(dwVersion);
        ok_long(SHGetValueW(HKEY_CURRENT_USER, REGSTR_COMPS, L"DeskHtmlVersion", NULL, &dwVersion, &cb), ERROR_SUCCESS);
        ok_long(dwVersion, 0x110);
    }

    /* The desktop item page */
    {
        WCHAR szFile[MAX_PATH];
        GetTempPathW(_countof(szFile), szFile);
        PathAppendW(szFile, L"adtest_item.htm");
        DeleteFileW(szFile);
        ZeroMemory(&out, sizeof(out));
        out.dwSize = sizeof(out);
        ok_hr(pad->GetDesktopItemBySource(L"about:blank#reactos-test-2", &out, 0), S_OK);
        ok_hr(pad->GenerateDesktopItemHtml(NULL, &out, 0), E_INVALIDARG);
        ok_hr(pad->GenerateDesktopItemHtml(szFile, &out, 0), S_OK);
        CHAR szContent[4096] = "";
        DWORD cbRead = 0;
        HANDLE hFile = CreateFileW(szFile, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        ok(hFile != INVALID_HANDLE_VALUE, "No item page\n");
        if (hFile != INVALID_HANDLE_VALUE)
        {
            ReadFile(hFile, szContent, sizeof(szContent) - 1, &cbRead, NULL);
            CloseHandle(hFile);
        }
        ok(strstr(szContent, "about:blank#reactos-test-2") != NULL, "Source missing from '%s'\n", szContent);
        DeleteFileW(szFile);
    }

    /* AddUrl */
    ok_hr(pad->AddUrl(NULL, NULL, NULL, ADDURL_SILENT), E_INVALIDARG);
    ok_hr(pad->AddUrl(NULL, L"about:blank#reactos-test-3", NULL, ADDURL_SILENT), S_OK);
    ZeroMemory(&out, sizeof(out));
    out.dwSize = sizeof(out);
    ok_hr(pad->GetDesktopItemBySource(L"about:blank#reactos-test-3", &out, 0), S_OK);
    ok_int(out.iComponentType, COMP_TYPE_WEBSITE);
    ok_int(out.fChecked, TRUE);

    /* Remove */
    for (int i = 1; i <= 3; ++i)
    {
        InitComponent(&comp, L"", COMP_TYPE_WEBSITE);
        StringCchPrintfW(comp.wszSource, _countof(comp.wszSource), L"about:blank#reactos-test-%d", i);
        ok_hr(pad->RemoveDesktopItem(&comp, 0), S_OK);
    }
    ok_hr(pad->RemoveDesktopItem(&comp, 0), E_FAIL);
    ok_hr(pad->GetDesktopItemCount(&count, 0), S_OK);
    ok_int(count, initial);
    ok_hr(pad->ApplyChanges(AD_APPLY_SAVE), S_OK);
    {
        CComPtr<IActiveDesktop> pad2;
        ok_hr(CreateActiveDesktop(&pad2), S_OK);
        if (pad2)
        {
            ok_hr(pad2->GetDesktopItemCount(&count, 0), S_OK);
            ok_int(count, initial);
        }
    }
}

START_TEST(IActiveDesktop)
{
    WCHAR szTile[16], szStyle[16];
    BOOL bHadTile, bHadStyle;
    SHELLSTATE ss = {};

    CoInitialize(NULL);

    /* Save what the tests change */
    GetCplString(L"TileWallpaper", szTile, _countof(szTile));
    bHadTile = SHGetValueW(HKEY_CURRENT_USER, REGSTR_DESKTOP, L"TileWallpaper", NULL, NULL, NULL) == ERROR_SUCCESS;
    GetCplString(L"WallpaperStyle", szStyle, _countof(szStyle));
    bHadStyle = SHGetValueW(HKEY_CURRENT_USER, REGSTR_DESKTOP, L"WallpaperStyle", NULL, NULL, NULL) == ERROR_SUCCESS;
    SHGetSetSettings(&ss, SSF_DESKTOPHTML, FALSE);

    Test_Wallpaper();
    Test_WallpaperOptions();
    Test_Components();

    /* Restore */
    SetCplString(L"TileWallpaper", bHadTile ? szTile : NULL);
    SetCplString(L"WallpaperStyle", bHadStyle ? szStyle : NULL);
    if (g_bComponents)
    {
        CComPtr<IActiveDesktop> pad;
        if (SUCCEEDED(CreateActiveDesktop(&pad)))
        {
            COMPONENTSOPT co = { sizeof(co) };
            pad->GetDesktopItemOptions(&co, 0);
            co.fActiveDesktop = ss.fDesktopHTML;
            pad->SetDesktopItemOptions(&co, 0);
            pad->ApplyChanges(AD_APPLY_SAVE);
        }
    }

    CoUninitialize();
}
