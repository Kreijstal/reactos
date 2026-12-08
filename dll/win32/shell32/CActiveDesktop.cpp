/*
 * PROJECT:     shell32
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     IActiveDesktop implementation
 * COPYRIGHT:   Copyright 2018 Mark Jansen (mark.jansen@reactos.org)
 */

#include "precomp.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell_ad);

/*
 * Persistence follows the Windows layout:
 *
 * HKCU\Control Panel\Desktop
 *     Wallpaper, WallpaperStyle, TileWallpaper, Pattern -- the wallpaper,
 *     set through SystemParametersInfo(SPI_SETDESKWALLPAPER).
 * HKCU\Software\Microsoft\Internet Explorer\Desktop\General
 *     WallpaperSource -- the wallpaper as chosen through IActiveDesktop.
 * HKCU\Software\Microsoft\Internet Explorer\Desktop\Components
 *     DeskHtmlVersion, DeskHtmlMinorVersion, Settings, GeneralFlags and one
 *     numbered subkey per desktop item.
 * SHELLSTATE::fDesktopHTML -- Active Desktop on/off.
 *
 * The generated desktop page lives in
 * %APPDATA%\Microsoft\Internet Explorer\Desktop.htt.
 */

#define REGSTR_PATH_DESKTOP_CPL     L"Control Panel\\Desktop"
#define REGSTR_PATH_IEDESKTOP       L"Software\\Microsoft\\Internet Explorer\\Desktop"
#define REGSTR_PATH_IEDESK_GENERAL  REGSTR_PATH_IEDESKTOP L"\\General"
#define REGSTR_PATH_IEDESK_COMPS    REGSTR_PATH_IEDESKTOP L"\\Components"

#define DESKHTML_VERSION        0x110
#define DESKHTML_MINOR_VERSION  5

/* Components\Settings */
#define COMPSETTING_ENABLE      0x00000001

/* Components\GeneralFlags */
#define COMPONENTS_DIRTY        0x00000004

/* Components\<n>\Flags */
#define COMP_FLAG_TYPE_MASK     0x0000000F
#define COMP_FLAG_SELECTED      0x00002000
#define COMP_FLAG_NOSCROLL      0x00004000

/* shell32 is compiled against the Vista headers but implements the wallpaper
 * styles of the Windows version it is built for */
#ifndef WPSTYLE_KEEPASPECT
#define WPSTYLE_KEEPASPECT  3
#define WPSTYLE_CROPTOFIT   4
#endif
#ifndef WPSTYLE_SPAN
#define WPSTYLE_SPAN        5
#endif
#if (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN8)
#define WPSTYLE_LAST        WPSTYLE_SPAN
#elif (DLL_EXPORT_VERSION >= _WIN32_WINNT_WIN7)
#define WPSTYLE_LAST        WPSTYLE_CROPTOFIT
#else
#define WPSTYLE_LAST        WPSTYLE_STRETCH
#endif

#define DEFAULT_COMPONENT_WIDTH     320
#define DEFAULT_COMPONENT_HEIGHT    240

/***********************************************************************
 *   Helpers
 */

static BOOL IsValidComponentSize(DWORD dwSize)
{
    return dwSize == sizeof(COMPONENT) || dwSize == sizeof(IE4COMPONENT);
}

static BOOL IsHtmlWallpaper(PCWSTR pszWallpaper)
{
    PCWSTR pszExt = PathFindExtensionW(pszWallpaper);
    return !_wcsicmp(pszExt, L".htm") || !_wcsicmp(pszExt, L".html") || !_wcsicmp(pszExt, L".htt");
}

static void RegReadString(HKEY hKey, PCWSTR pszValue, CStringW &Out)
{
    WCHAR szBuffer[INTERNET_MAX_URL_LENGTH];
    DWORD cb = sizeof(szBuffer), dwType;

    Out.Empty();
    if (RegQueryValueExW(hKey, pszValue, NULL, &dwType, (PBYTE)szBuffer, &cb) != ERROR_SUCCESS)
        return;
    if (dwType != REG_SZ && dwType != REG_EXPAND_SZ)
        return;
    szBuffer[min(cb / sizeof(WCHAR), _countof(szBuffer) - 1)] = UNICODE_NULL;

    if (dwType == REG_EXPAND_SZ)
    {
        WCHAR szExpanded[INTERNET_MAX_URL_LENGTH];
        if (ExpandEnvironmentStringsW(szBuffer, szExpanded, _countof(szExpanded)))
        {
            Out = szExpanded;
            return;
        }
    }
    Out = szBuffer;
}

static void RegReadStringW(HKEY hKey, PCWSTR pszValue, PWSTR pszOut, UINT cchOut)
{
    CStringW str;
    RegReadString(hKey, pszValue, str);
    StringCchCopyW(pszOut, cchOut, str);
}

static DWORD RegReadDword(HKEY hKey, PCWSTR pszValue, DWORD dwDefault)
{
    DWORD dwValue, cb = sizeof(dwValue), dwType;
    if (RegQueryValueExW(hKey, pszValue, NULL, &dwType, (PBYTE)&dwValue, &cb) != ERROR_SUCCESS ||
        dwType != REG_DWORD || cb != sizeof(dwValue))
    {
        return dwDefault;
    }
    return dwValue;
}

static BOOL RegReadBinary(HKEY hKey, PCWSTR pszValue, PVOID pData, DWORD cbData)
{
    DWORD cb = cbData, dwType;
    return RegQueryValueExW(hKey, pszValue, NULL, &dwType, (PBYTE)pData, &cb) == ERROR_SUCCESS &&
           dwType == REG_BINARY && cb == cbData;
}

static LSTATUS RegWriteString(HKEY hKey, PCWSTR pszValue, PCWSTR pszData)
{
    return RegSetValueExW(hKey, pszValue, 0, REG_SZ, (const BYTE *)pszData,
                          (DWORD)(wcslen(pszData) + 1) * sizeof(WCHAR));
}

static LSTATUS RegWriteDword(HKEY hKey, PCWSTR pszValue, DWORD dwData)
{
    return RegSetValueExW(hKey, pszValue, 0, REG_DWORD, (const BYTE *)&dwData, sizeof(dwData));
}

/* WallpaperStyle/TileWallpaper strings, as Windows writes them */
static void WallpaperStyleToRegistry(DWORD dwStyle, PCWSTR *ppszStyle, PCWSTR *ppszTile)
{
    *ppszTile = L"0";
    switch (dwStyle)
    {
        case WPSTYLE_CENTER:     *ppszStyle = L"0"; break;
        case WPSTYLE_TILE:       *ppszStyle = L"0"; *ppszTile = L"1"; break;
        case WPSTYLE_STRETCH:    *ppszStyle = L"2"; break;
        case WPSTYLE_KEEPASPECT: *ppszStyle = L"6"; break;
        case WPSTYLE_SPAN:       *ppszStyle = L"22"; break;
        case WPSTYLE_CROPTOFIT:
        default:                 *ppszStyle = L"10"; break;
    }
}

static BOOL RegReadStyleNumber(HKEY hKey, PCWSTR pszValue, INT *pnValue)
{
    WCHAR szValue[32];
    DWORD cb = sizeof(szValue) - sizeof(WCHAR), dwType;

    ZeroMemory(szValue, sizeof(szValue));
    if (RegQueryValueExW(hKey, pszValue, NULL, &dwType, (PBYTE)szValue, &cb) != ERROR_SUCCESS ||
        (dwType != REG_SZ && dwType != REG_EXPAND_SZ))
    {
        return FALSE;
    }
    /* Leading digits only, as StrToInt: "02" is 2, " 2" and "abc" are 0 */
    *pnValue = StrToIntW(szValue);
    return TRUE;
}

/* The style the window manager uses, read back as Windows does */
static DWORD WallpaperStyleFromRegistry()
{
    HKEY hKey;
    INT nTile, nStyle;
    BOOL bTile, bStyle;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_DESKTOP_CPL, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return WPSTYLE_TILE;
    bTile = RegReadStyleNumber(hKey, L"TileWallpaper", &nTile);
    bStyle = RegReadStyleNumber(hKey, L"WallpaperStyle", &nStyle);
    RegCloseKey(hKey);

    if (!bTile || nTile != 0)
        return WPSTYLE_TILE;
    if (!bStyle)
        return WPSTYLE_CROPTOFIT;

    /* The registry values are bit fields: 2 stretches, 6 keeps the aspect
     * ratio, 10 crops to fit, 22 spans */
    if (nStyle == 0)
        return WPSTYLE_CENTER;
    if ((nStyle & 0x12) == 0x12)
        return WPSTYLE_SPAN;
    if ((nStyle & 0x0A) == 0x0A)
        return WPSTYLE_CROPTOFIT;
    if ((nStyle & 0x06) == 0x06)
        return WPSTYLE_KEEPASPECT;
    if (nStyle & 0x02)
        return WPSTYLE_STRETCH;
    return WPSTYLE_KEEPASPECT;
}

static void ReadWallpaperFromRegistry(CStringW &Wallpaper)
{
    HKEY hKey;
    Wallpaper.Empty();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_DESKTOP_CPL, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegReadString(hKey, L"Wallpaper", Wallpaper);
        RegCloseKey(hKey);
    }
    /* Environment variables are expanded, whatever the value type */
    WCHAR szExpanded[MAX_PATH];
    if (Wallpaper.Find(L'%') >= 0 && ExpandEnvironmentStringsW(Wallpaper, szExpanded, _countof(szExpanded)))
        Wallpaper = szExpanded;
}

static void HtmlEscape(CStringW &Out, PCWSTR pszText)
{
    for (; *pszText; ++pszText)
    {
        switch (*pszText)
        {
            case L'&':  Out += L"&amp;"; break;
            case L'<':  Out += L"&lt;"; break;
            case L'>':  Out += L"&gt;"; break;
            case L'"':  Out += L"&quot;"; break;
            case L'\'': Out += L"&#39;"; break;
            default:    Out += *pszText; break;
        }
    }
}

/* Local paths become file: URLs, URLs (and "about:" pages) are kept */
static void SourceToUrl(PCWSTR pszSource, CStringW &Url)
{
    if (PathIsURLW(pszSource) || !_wcsnicmp(pszSource, L"about:", 6))
    {
        Url = pszSource;
        return;
    }

    WCHAR szUrl[INTERNET_MAX_URL_LENGTH];
    DWORD cchUrl = _countof(szUrl);
    if (SUCCEEDED(UrlCreateFromPathW(pszSource, szUrl, &cchUrl, 0)))
        Url = szUrl;
    else
        Url = pszSource;
}

static HRESULT WriteUtf8File(PCWSTR pszFileName, const CStringW &Text, BOOL *pbChanged = NULL)
{
    int cb = WideCharToMultiByte(CP_UTF8, 0, Text, Text.GetLength(), NULL, 0, NULL, NULL);
    CHeapPtr<CHAR> buffer;
    if (cb && !buffer.Allocate(cb))
        return E_OUTOFMEMORY;
    if (cb)
        WideCharToMultiByte(CP_UTF8, 0, Text, Text.GetLength(), buffer, cb, NULL, NULL);

    if (pbChanged)
    {
        /* Leave an identical file alone, so that its readers need not reload it */
        *pbChanged = TRUE;
        HANDLE hOld = CreateFileW(pszFileName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        if (hOld != INVALID_HANDLE_VALUE)
        {
            DWORD cbOld = GetFileSize(hOld, NULL), cbRead = 0;
            CHeapPtr<CHAR> old;
            if (cbOld == (DWORD)cb && old.Allocate(cb + 1) &&
                ReadFile(hOld, (PCHAR)old, cb, &cbRead, NULL) && cbRead == (DWORD)cb &&
                !memcmp((PCHAR)old, (PCHAR)buffer, cb))
            {
                *pbChanged = FALSE;
            }
            CloseHandle(hOld);
            if (!*pbChanged)
                return S_OK;
        }
    }

    HANDLE hFile = CreateFileW(pszFileName, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(GetLastError());

    DWORD cbWritten = 0;
    BOOL bOk = WriteFile(hFile, (LPCVOID)(PCHAR)buffer, cb, &cbWritten, NULL) && cbWritten == (DWORD)cb;
    DWORD dwError = GetLastError();
    CloseHandle(hFile);
    return bOk ? S_OK : HRESULT_FROM_WIN32(dwError);
}

static void AppendColor(CStringW &Html, COLORREF cr)
{
    WCHAR szColor[16];
    StringCchPrintfW(szColor, _countof(szColor), L"#%02x%02x%02x",
                     GetRValue(cr), GetGValue(cr), GetBValue(cr));
    Html += szColor;
}

static void AppendInt(CStringW &Html, LONG Value)
{
    WCHAR szValue[16];
    StringCchPrintfW(szValue, _countof(szValue), L"%ld", Value);
    Html += szValue;
}

HRESULT SHELL32_GetDesktopHtmlPath(PWSTR pszPath, UINT cchPath)
{
    WCHAR szPath[MAX_PATH];
    HRESULT hr = SHGetFolderPathW(NULL, CSIDL_APPDATA | CSIDL_FLAG_CREATE, NULL, SHGFP_TYPE_CURRENT, szPath);
    if (FAILED(hr))
        return hr;
    if (!PathAppendW(szPath, L"Microsoft\\Internet Explorer"))
        return E_FAIL;
    int err = SHCreateDirectoryExW(NULL, szPath, NULL);
    if (err != ERROR_SUCCESS && err != ERROR_ALREADY_EXISTS && err != ERROR_FILE_EXISTS)
        return HRESULT_FROM_WIN32(err);
    if (!PathAppendW(szPath, L"Desktop.htt"))
        return E_FAIL;
    return StringCchCopyW(pszPath, cchPath, szPath);
}

/***********************************************************************
 *   IActiveDesktop implementation
 */

CActiveDesktop::CActiveDesktop() :
    m_WallpaperStyle(WPSTYLE_CENTER),
    m_fActiveDesktop(FALSE),
    m_fEnableComponents(TRUE),
    m_bWallpaperDirty(FALSE),
    m_bStyleDirty(FALSE),
    m_bPatternDirty(FALSE),
    m_bOptionsDirty(FALSE),
    m_bComponentsDirty(FALSE)
{
}

CActiveDesktop::~CActiveDesktop()
{
    ClearComponents();
}

HRESULT WINAPI CActiveDesktop::FinalConstruct()
{
    LoadState();
    return S_OK;
}

void CActiveDesktop::ClearComponents()
{
    for (int i = 0; i < m_Components.GetSize(); ++i)
        delete m_Components[i];
    m_Components.RemoveAll();
}

void CActiveDesktop::LoadState()
{
    HKEY hKey;

    ReadWallpaperFromRegistry(m_Wallpaper);
    m_WallpaperStyle = WallpaperStyleFromRegistry();

    m_Pattern.Empty();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_DESKTOP_CPL, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegReadString(hKey, L"Pattern", m_Pattern);
        RegCloseKey(hKey);
    }

    SHELLSTATE ss = {};
    SHGetSetSettings(&ss, SSF_DESKTOPHTML, FALSE);
    m_fActiveDesktop = !!ss.fDesktopHTML;

    m_fEnableComponents = TRUE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_IEDESK_COMPS, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS)
    {
        m_fEnableComponents = !!(RegReadDword(hKey, L"Settings", COMPSETTING_ENABLE) & COMPSETTING_ENABLE);
        RegCloseKey(hKey);
    }

    LoadComponents();
}

void CActiveDesktop::LoadComponents()
{
    HKEY hKey;

    ClearComponents();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_IEDESK_COMPS, 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return;

    /* The subkeys are numbered; keep their numeric order */
    DWORD cSubKeys = 0;
    RegQueryInfoKeyW(hKey, NULL, NULL, NULL, &cSubKeys, NULL, NULL, NULL, NULL, NULL, NULL, NULL);

    for (DWORD dwIndex = 0, cFound = 0; cFound < cSubKeys && dwIndex < cSubKeys + 1024; ++dwIndex)
    {
        WCHAR szName[16];
        HKEY hItem;

        StringCchPrintfW(szName, _countof(szName), L"%lu", dwIndex);
        if (RegOpenKeyExW(hKey, szName, 0, KEY_QUERY_VALUE, &hItem) != ERROR_SUCCESS)
            continue;
        ++cFound;

        COMPONENT *pComp = new COMPONENT;
        ZeroMemory(pComp, sizeof(*pComp));
        pComp->dwSize = sizeof(*pComp);
        pComp->dwID = dwIndex;

        DWORD dwFlags = RegReadDword(hItem, L"Flags", COMP_TYPE_WEBSITE);
        pComp->iComponentType = dwFlags & COMP_FLAG_TYPE_MASK;
        pComp->fChecked = !!(dwFlags & COMP_FLAG_SELECTED);
        pComp->fNoScroll = !!(dwFlags & COMP_FLAG_NOSCROLL);

        if (!RegReadBinary(hItem, L"Position", &pComp->cpPos, sizeof(pComp->cpPos)))
        {
            pComp->cpPos.iLeft = COMPONENT_DEFAULT_LEFT;
            pComp->cpPos.iTop = COMPONENT_DEFAULT_TOP;
        }
        pComp->cpPos.dwSize = sizeof(pComp->cpPos);

        RegReadStringW(hItem, L"FriendlyName", pComp->wszFriendlyName, _countof(pComp->wszFriendlyName));
        RegReadStringW(hItem, L"Source", pComp->wszSource, _countof(pComp->wszSource));
        RegReadStringW(hItem, L"SubscribedURL", pComp->wszSubscribedURL, _countof(pComp->wszSubscribedURL));

        pComp->dwCurItemState = RegReadDword(hItem, L"CurrentState", IS_NORMAL);
        if (!RegReadBinary(hItem, L"OriginalStateInfo", &pComp->csiOriginal, sizeof(pComp->csiOriginal)))
        {
            pComp->csiOriginal.iLeft = pComp->cpPos.iLeft;
            pComp->csiOriginal.iTop = pComp->cpPos.iTop;
            pComp->csiOriginal.dwWidth = pComp->cpPos.dwWidth;
            pComp->csiOriginal.dwHeight = pComp->cpPos.dwHeight;
            pComp->csiOriginal.dwItemState = IS_NORMAL;
        }
        if (!RegReadBinary(hItem, L"RestoredStateInfo", &pComp->csiRestored, sizeof(pComp->csiRestored)))
            pComp->csiRestored = pComp->csiOriginal;
        pComp->csiOriginal.dwSize = sizeof(pComp->csiOriginal);
        pComp->csiRestored.dwSize = sizeof(pComp->csiRestored);

        RegCloseKey(hItem);
        m_Components.Add(pComp);
    }

    RegCloseKey(hKey);
}

int CActiveDesktop::FindComponentById(DWORD dwID) const
{
    for (int i = 0; i < m_Components.GetSize(); ++i)
    {
        if (m_Components[i]->dwID == dwID)
            return i;
    }
    return -1;
}

int CActiveDesktop::FindComponentBySource(PCWSTR pszSource) const
{
    for (int i = 0; i < m_Components.GetSize(); ++i)
    {
        if (!_wcsicmp(m_Components[i]->wszSource, pszSource))
            return i;
    }
    return -1;
}

DWORD CActiveDesktop::NextComponentId() const
{
    DWORD dwID = 0;
    for (int i = 0; i < m_Components.GetSize(); ++i)
        dwID = max(dwID, m_Components[i]->dwID + 1);
    return dwID;
}

/* Resolve COMPONENT_DEFAULT_LEFT/TOP and missing sizes into a position on the
 * primary work area, cascading new items down its right edge. */
void CActiveDesktop::PlaceComponent(COMPONENT *pComp) const
{
    RECT rcWork;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0))
        SetRect(&rcWork, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));

    if (pComp->cpPos.dwWidth == 0 || pComp->cpPos.dwWidth == (DWORD)-1)
        pComp->cpPos.dwWidth = DEFAULT_COMPONENT_WIDTH;
    if (pComp->cpPos.dwHeight == 0 || pComp->cpPos.dwHeight == (DWORD)-1)
        pComp->cpPos.dwHeight = DEFAULT_COMPONENT_HEIGHT;

    INT nCascade = 24 * (m_Components.GetSize() % 8);
    if (pComp->cpPos.iLeft == COMPONENT_DEFAULT_LEFT)
        pComp->cpPos.iLeft = max(rcWork.left, rcWork.right - (LONG)pComp->cpPos.dwWidth - 32 - nCascade);
    if (pComp->cpPos.iTop == COMPONENT_DEFAULT_TOP)
        pComp->cpPos.iTop = rcWork.top + 32 + nCascade;
    if (pComp->cpPos.izIndex == 0)
        pComp->cpPos.izIndex = 1000 + m_Components.GetSize();
}

BOOL CActiveDesktop::IsDesktopHtml() const
{
    if (!m_fActiveDesktop)
        return FALSE;
    if (IsHtmlWallpaper(m_Wallpaper))
        return TRUE;
    if (!m_fEnableComponents)
        return FALSE;
    for (int i = 0; i < m_Components.GetSize(); ++i)
    {
        if (m_Components[i]->fChecked)
            return TRUE;
    }
    return FALSE;
}

HRESULT CActiveDesktop::SaveState(BOOL bForce)
{
    HKEY hKey;
    LSTATUS err;

    if (bForce || m_bStyleDirty || m_bPatternDirty)
    {
        err = RegCreateKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_DESKTOP_CPL, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL);
        if (err == ERROR_SUCCESS)
        {
            if (bForce || m_bStyleDirty)
            {
                PCWSTR pszStyle, pszTile;
                WallpaperStyleToRegistry(m_WallpaperStyle, &pszStyle, &pszTile);
                RegWriteString(hKey, L"TileWallpaper", pszTile);
                RegWriteString(hKey, L"WallpaperStyle", pszStyle);
            }
            if (bForce || m_bPatternDirty)
                RegWriteString(hKey, L"Pattern", m_Pattern);
            RegCloseKey(hKey);
        }
        /* Windows keeps writing a style once set; only the pattern is done */
        m_bPatternDirty = FALSE;
    }

    if (bForce || m_bWallpaperDirty)
    {
        /* The wallpaper as chosen, then the one the window manager paints.
         * The window manager only loads bitmaps: for a web page it keeps
         * the registry setting but no bitmap, and the page is up to the
         * Active Desktop. */
        err = RegCreateKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_IEDESK_GENERAL, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL);
        if (err == ERROR_SUCCESS)
        {
            RegWriteString(hKey, L"WallpaperSource", m_Wallpaper);
            RegCloseKey(hKey);
        }
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)(PCWSTR)m_Wallpaper,
                              SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE);
        m_bWallpaperDirty = FALSE;
    }

    if (bForce || m_bComponentsDirty || m_bOptionsDirty)
    {
        err = RegCreateKeyExW(HKEY_CURRENT_USER, REGSTR_PATH_IEDESK_COMPS, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &hKey, NULL);
        if (err != ERROR_SUCCESS)
            return HRESULT_FROM_WIN32(err);

        RegWriteDword(hKey, L"DeskHtmlVersion", DESKHTML_VERSION);
        RegWriteDword(hKey, L"DeskHtmlMinorVersion", DESKHTML_MINOR_VERSION);
        RegWriteDword(hKey, L"Settings", m_fEnableComponents ? COMPSETTING_ENABLE : 0);
        RegWriteDword(hKey, L"GeneralFlags", RegReadDword(hKey, L"GeneralFlags", 0) & ~COMPONENTS_DIRTY);

        if (bForce || m_bComponentsDirty)
        {
            /* Drop the numbered subkeys, then write the current set */
            for (;;)
            {
                WCHAR szName[64];
                DWORD cchName = _countof(szName);
                if (RegEnumKeyExW(hKey, 0, szName, &cchName, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                    break;
                if (SHDeleteKeyW(hKey, szName) != ERROR_SUCCESS)
                    break;
            }

            for (int i = 0; i < m_Components.GetSize(); ++i)
            {
                COMPONENT *pComp = m_Components[i];
                WCHAR szName[16];
                HKEY hItem;

                /* The subkey number is the item identifier */
                pComp->dwID = i;
                StringCchPrintfW(szName, _countof(szName), L"%d", i);
                if (RegCreateKeyExW(hKey, szName, 0, NULL, 0, KEY_SET_VALUE, NULL, &hItem, NULL) != ERROR_SUCCESS)
                    continue;

                DWORD dwFlags = pComp->iComponentType & COMP_FLAG_TYPE_MASK;
                if (pComp->fChecked)
                    dwFlags |= COMP_FLAG_SELECTED;
                if (pComp->fNoScroll)
                    dwFlags |= COMP_FLAG_NOSCROLL;

                RegWriteString(hItem, L"Source", pComp->wszSource);
                RegWriteString(hItem, L"SubscribedURL", pComp->wszSubscribedURL);
                RegWriteString(hItem, L"FriendlyName", pComp->wszFriendlyName);
                RegWriteDword(hItem, L"Flags", dwFlags);
                RegSetValueExW(hItem, L"Position", 0, REG_BINARY, (const BYTE *)&pComp->cpPos, sizeof(pComp->cpPos));
                RegWriteDword(hItem, L"CurrentState", pComp->dwCurItemState);
                RegSetValueExW(hItem, L"OriginalStateInfo", 0, REG_BINARY, (const BYTE *)&pComp->csiOriginal, sizeof(pComp->csiOriginal));
                RegSetValueExW(hItem, L"RestoredStateInfo", 0, REG_BINARY, (const BYTE *)&pComp->csiRestored, sizeof(pComp->csiRestored));
                RegCloseKey(hItem);
            }
        }
        RegCloseKey(hKey);

        /* Active Desktop on/off */
        if (bForce || m_bOptionsDirty)
        {
            SHELLSTATE ss = {};
            ss.fDesktopHTML = m_fActiveDesktop;
            SHGetSetSettings(&ss, SSF_DESKTOPHTML, TRUE);
        }
        m_bComponentsDirty = m_bOptionsDirty = FALSE;
    }

    return S_OK;
}

void CActiveDesktop::BuildComponentHtml(CStringW &Html, const COMPONENT *pComp) const
{
    CStringW Url;
    LONG x = pComp->cpPos.iLeft, y = pComp->cpPos.iTop;
    LONG cx = pComp->cpPos.dwWidth, cy = pComp->cpPos.dwHeight;

    if (pComp->dwCurItemState & IS_FULLSCREEN)
    {
        RECT rcWork;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
        x = rcWork.left;
        y = rcWork.top;
        cx = rcWork.right - rcWork.left;
        cy = rcWork.bottom - rcWork.top;
    }

    SourceToUrl(pComp->wszSource, Url);

    CStringW Style;
    Style += L"position:absolute;left:";
    AppendInt(Style, x);
    Style += L"px;top:";
    AppendInt(Style, y);
    Style += L"px;width:";
    AppendInt(Style, cx);
    Style += L"px;height:";
    AppendInt(Style, cy);
    Style += L"px;z-index:";
    AppendInt(Style, pComp->cpPos.izIndex);
    Style += L";";

    WCHAR szId[32];
    StringCchPrintfW(szId, _countof(szId), L"DeskItem%lu", pComp->dwID);

    switch (pComp->iComponentType)
    {
        case COMP_TYPE_PICTURE:
            Html += L"<img id=\"";
            Html += szId;
            Html += L"\" class=\"deskitem\" src=\"";
            HtmlEscape(Html, Url);
            Html += L"\" alt=\"";
            HtmlEscape(Html, pComp->wszFriendlyName);
            Html += L"\" style=\"";
            Html += Style;
            Html += L"\">\r\n";
            break;

        case COMP_TYPE_CONTROL:
        {
            /* The source names the control class */
            PCWSTR pszClass = pComp->wszSource;
            if (!_wcsnicmp(pszClass, L"clsid:", 6))
                pszClass += 6;
            Html += L"<object id=\"";
            Html += szId;
            Html += L"\" class=\"deskitem\" classid=\"clsid:";
            HtmlEscape(Html, pszClass);
            Html += L"\" style=\"";
            Html += Style;
            Html += L"\"></object>\r\n";
            break;
        }

        case COMP_TYPE_HTMLDOC:
        case COMP_TYPE_WEBSITE:
        case COMP_TYPE_CFHTML:
        default:
            Html += L"<iframe id=\"";
            Html += szId;
            Html += L"\" class=\"deskitem\" name=\"";
            Html += szId;
            Html += L"\" src=\"";
            HtmlEscape(Html, Url);
            Html += L"\" title=\"";
            HtmlEscape(Html, pComp->wszFriendlyName);
            Html += L"\" frameborder=\"0\" scrolling=\"";
            Html += pComp->fNoScroll ? L"no" : L"auto";
            Html += L"\" style=\"";
            Html += Style;
            Html += L"\"></iframe>\r\n";
            break;
    }
}

HRESULT CActiveDesktop::GenerateDesktopHtml(CStringW *pContent)
{
    WCHAR szPath[MAX_PATH];
    HRESULT hr = SHELL32_GetDesktopHtmlPath(szPath, _countof(szPath));
    if (FAILED(hr))
        return hr;

    CStringW Html, Url;
    Html += L"<!-- This file was generated by the ReactOS Active Desktop. Changes are overwritten. -->\r\n";
    Html += L"<html>\r\n<head>\r\n";
    Html += L"<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">\r\n";
    Html += L"<style>\r\n";
    Html += L"html, body { margin: 0; padding: 0; width: 100%; height: 100%; overflow: hidden; }\r\n";
    Html += L"body { background-color: ";
    AppendColor(Html, GetSysColor(COLOR_DESKTOP));
    Html += L";";

    BOOL bHtmlWallpaper = IsHtmlWallpaper(m_Wallpaper);
    if (!m_Wallpaper.IsEmpty() && !bHtmlWallpaper)
    {
        SourceToUrl(m_Wallpaper, Url);
        Html += L" background-image: url(\"";
        HtmlEscape(Html, Url);
        Html += L"\");";
        switch (m_WallpaperStyle)
        {
            case WPSTYLE_TILE:
                Html += L" background-repeat: repeat;";
                break;
            case WPSTYLE_STRETCH:
                Html += L" background-repeat: no-repeat; background-size: 100% 100%;";
                break;
            case WPSTYLE_KEEPASPECT:
                Html += L" background-repeat: no-repeat; background-position: center; background-size: contain;";
                break;
            case WPSTYLE_CROPTOFIT:
            case WPSTYLE_SPAN:
                Html += L" background-repeat: no-repeat; background-position: center; background-size: cover;";
                break;
            case WPSTYLE_CENTER:
            default:
                Html += L" background-repeat: no-repeat; background-position: center;";
                break;
        }
    }
    Html += L" }\r\n";
    Html += L"#DeskWallpaper { position: absolute; left: 0; top: 0; width: 100%; height: 100%; border: 0; z-index: 0; }\r\n";
    Html += L"</style>\r\n</head>\r\n";
    Html += L"<body scroll=\"no\">\r\n";

    if (bHtmlWallpaper)
    {
        /* A web page wallpaper fills the whole background */
        SourceToUrl(m_Wallpaper, Url);
        Html += L"<iframe id=\"DeskWallpaper\" name=\"DeskWallpaper\" src=\"";
        HtmlEscape(Html, Url);
        Html += L"\" frameborder=\"0\" scrolling=\"no\"></iframe>\r\n";
    }

    if (m_fEnableComponents)
    {
        for (int i = 0; i < m_Components.GetSize(); ++i)
        {
            if (m_Components[i]->fChecked)
                BuildComponentHtml(Html, m_Components[i]);
        }
    }

    Html += L"</body>\r\n</html>\r\n";

    if (pContent)
        *pContent = Html;

    BOOL bChanged;
    return WriteUtf8File(szPath, Html, &bChanged);
}

void CActiveDesktop::RefreshDesktop()
{
    /* The desktop view re-reads the Active Desktop state (SHELLSTATE and
     * the desktop items) and reloads its page */
    DWORD_PTR dwResult;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ShellState",
                        SMTO_ABORTIFHUNG, 5000, &dwResult);
}

HRESULT WINAPI CActiveDesktop::ApplyChanges(DWORD dwFlags)
{
    HRESULT hr = S_OK;

    TRACE("(%p)->(0x%lx)\n", this, dwFlags);

    if (dwFlags & AD_APPLY_SAVE)
    {
        hr = SaveState(!!(dwFlags & AD_APPLY_FORCE));
        if (FAILED(hr))
            return hr;
    }

    if (dwFlags & AD_APPLY_HTMLGEN)
    {
        hr = GenerateDesktopHtml();
        if (FAILED(hr))
            return hr;
    }

    if (dwFlags & (AD_APPLY_REFRESH | AD_APPLY_BUFFERED_REFRESH | AD_APPLY_DYNAMICREFRESH))
        RefreshDesktop();

    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetWallpaper(PWSTR pwszWallpaper, UINT cchWallpaper, DWORD dwFlags)
{
    TRACE("(%p)->(%p %u 0x%lx)\n", this, pwszWallpaper, cchWallpaper, dwFlags);

    if (!pwszWallpaper || !cchWallpaper || dwFlags > AD_GETWP_LAST_APPLIED)
        return E_INVALIDARG;

    if (dwFlags == AD_GETWP_LAST_APPLIED)
    {
        /* What the window manager was last given */
        CStringW Applied;
        ReadWallpaperFromRegistry(Applied);
        return StringCchCopyW(pwszWallpaper, cchWallpaper, Applied);
    }

    return StringCchCopyW(pwszWallpaper, cchWallpaper, m_Wallpaper);
}

HRESULT WINAPI CActiveDesktop::SetWallpaper(PCWSTR pwszWallpaper, DWORD dwReserved)
{
    TRACE("(%p)->(%s 0x%lx)\n", this, debugstr_w(pwszWallpaper), dwReserved);

    if (!pwszWallpaper)
        return E_INVALIDARG;

    m_bWallpaperDirty = TRUE;
    if (wcslen(pwszWallpaper) >= MAX_PATH)
    {
        m_Wallpaper.Empty();
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    WCHAR szExpanded[MAX_PATH];
    DWORD cch = ExpandEnvironmentStringsW(pwszWallpaper, szExpanded, _countof(szExpanded));
    if (!cch || cch > _countof(szExpanded))
    {
        m_Wallpaper.Empty();
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    m_Wallpaper = szExpanded;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetWallpaperOptions(LPWALLPAPEROPT pwpo, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pwpo, dwReserved);

    if (!pwpo || pwpo->dwSize != sizeof(*pwpo))
        return E_INVALIDARG;

    /* As on Windows, this reports the applied style, not a pending one */
    pwpo->dwStyle = WallpaperStyleFromRegistry();
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::SetWallpaperOptions(LPCWALLPAPEROPT pwpo, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pwpo, dwReserved);

    if (!pwpo || pwpo->dwSize != sizeof(*pwpo))
        return E_INVALIDARG;

    /* Styles past the last one are saved as "crop to fit", like Windows does */
    m_WallpaperStyle = (pwpo->dwStyle > WPSTYLE_LAST) ? WPSTYLE_CROPTOFIT : pwpo->dwStyle;
    m_bStyleDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetPattern(PWSTR pwszPattern, UINT cchPattern, DWORD dwReserved)
{
    TRACE("(%p)->(%p %u 0x%lx)\n", this, pwszPattern, cchPattern, dwReserved);

    if (!pwszPattern || !cchPattern)
        return E_INVALIDARG;

    return StringCchCopyW(pwszPattern, cchPattern, m_Pattern);
}

HRESULT WINAPI CActiveDesktop::SetPattern(PCWSTR pwszPattern, DWORD dwReserved)
{
    TRACE("(%p)->(%s 0x%lx)\n", this, debugstr_w(pwszPattern), dwReserved);

    if (!pwszPattern)
        return E_INVALIDARG;

    m_Pattern = pwszPattern;
    m_bPatternDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetDesktopItemOptions(LPCOMPONENTSOPT pco, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pco, dwReserved);

    if (!pco || pco->dwSize != sizeof(*pco))
        return E_INVALIDARG;

    pco->fEnableComponents = m_fEnableComponents;
    pco->fActiveDesktop = m_fActiveDesktop;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::SetDesktopItemOptions(LPCCOMPONENTSOPT pco, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pco, dwReserved);

    if (!pco || pco->dwSize != sizeof(*pco))
        return E_INVALIDARG;

    m_fEnableComponents = !!pco->fEnableComponents;
    m_fActiveDesktop = !!pco->fActiveDesktop;
    m_bOptionsDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::AddDesktopItem(LPCCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pcomp, dwReserved);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize) || !pcomp->wszSource[0])
        return E_INVALIDARG;
    if (pcomp->iComponentType < COMP_TYPE_HTMLDOC || pcomp->iComponentType > COMP_TYPE_MAX)
        return E_INVALIDARG;

    /* A source is on the desktop at most once */
    if (FindComponentBySource(pcomp->wszSource) >= 0)
        return E_FAIL;

    COMPONENT *pComp = new COMPONENT;
    ZeroMemory(pComp, sizeof(*pComp));
    CopyMemory(pComp, pcomp, pcomp->dwSize);
    pComp->dwSize = sizeof(*pComp);
    pComp->dwID = NextComponentId();
    pComp->fDirty = FALSE;
    pComp->cpPos.dwSize = sizeof(pComp->cpPos);
    PlaceComponent(pComp);

    if (pcomp->dwSize == sizeof(IE4COMPONENT) || !(pComp->dwCurItemState & IS_VALIDSIZESTATEBITS))
        pComp->dwCurItemState = IS_NORMAL;
    if (pcomp->dwSize == sizeof(IE4COMPONENT) || pComp->csiOriginal.dwSize != sizeof(COMPSTATEINFO))
    {
        pComp->csiOriginal.dwSize = sizeof(COMPSTATEINFO);
        pComp->csiOriginal.iLeft = pComp->cpPos.iLeft;
        pComp->csiOriginal.iTop = pComp->cpPos.iTop;
        pComp->csiOriginal.dwWidth = pComp->cpPos.dwWidth;
        pComp->csiOriginal.dwHeight = pComp->cpPos.dwHeight;
        pComp->csiOriginal.dwItemState = IS_NORMAL;
    }
    if (pcomp->dwSize == sizeof(IE4COMPONENT) || pComp->csiRestored.dwSize != sizeof(COMPSTATEINFO))
        pComp->csiRestored = pComp->csiOriginal;
    if (!pComp->wszSubscribedURL[0])
        StringCchCopyW(pComp->wszSubscribedURL, _countof(pComp->wszSubscribedURL), pComp->wszSource);

    m_Components.Add(pComp);
    m_bComponentsDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::AddDesktopItemWithUI(HWND hwnd, LPCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%p %p 0x%lx)\n", this, hwnd, pcomp, dwReserved);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize) || !pcomp->wszSource[0])
        return E_INVALIDARG;

    if (FindComponentBySource(pcomp->wszSource) >= 0)
        return E_FAIL;

    /* Let the user confirm the new item */
    CStringW strTitle(MAKEINTRESOURCEW(IDS_ACTIVEDESKTOP_ADDTITLE));
    CStringW strFormat(MAKEINTRESOURCEW(IDS_ACTIVEDESKTOP_ADDPROMPT));
    CStringW strPrompt;
    strPrompt.Format(strFormat, pcomp->wszFriendlyName[0] ? pcomp->wszFriendlyName : pcomp->wszSource);
    if (MessageBoxW(hwnd, strPrompt, strTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return HRESULT_FROM_WIN32(ERROR_CANCELLED);

    HRESULT hr = AddDesktopItem(pcomp, 0);
    if (FAILED(hr))
        return hr;

    /* Report the identifier and position that were assigned */
    COMPONENT *pAdded = m_Components[m_Components.GetSize() - 1];
    pcomp->dwID = pAdded->dwID;
    pcomp->cpPos = pAdded->cpPos;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::ModifyDesktopItem(LPCCOMPONENT pcomp, DWORD dwFlags)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pcomp, dwFlags);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;
    if ((dwFlags & ~COMP_ELEM_ALL) || (pcomp->dwSize == sizeof(IE4COMPONENT) &&
        (dwFlags & (COMP_ELEM_ORIGINAL_CSI | COMP_ELEM_RESTORED_CSI | COMP_ELEM_CURITEMSTATE))))
    {
        return E_INVALIDARG;
    }

    /* The item is identified by its source */
    int i = FindComponentBySource(pcomp->wszSource);
    if (i < 0)
        return E_FAIL;

    COMPONENT *pComp = m_Components[i];
    if (dwFlags & COMP_ELEM_TYPE)
    {
        if (pcomp->iComponentType < COMP_TYPE_HTMLDOC || pcomp->iComponentType > COMP_TYPE_MAX)
            return E_INVALIDARG;
        pComp->iComponentType = pcomp->iComponentType;
    }
    if (dwFlags & COMP_ELEM_CHECKED)
        pComp->fChecked = !!pcomp->fChecked;
    if (dwFlags & COMP_ELEM_DIRTY)
        pComp->fDirty = !!pcomp->fDirty;
    if (dwFlags & COMP_ELEM_NOSCROLL)
        pComp->fNoScroll = !!pcomp->fNoScroll;
    if (dwFlags & COMP_ELEM_POS_LEFT)
        pComp->cpPos.iLeft = pcomp->cpPos.iLeft;
    if (dwFlags & COMP_ELEM_POS_TOP)
        pComp->cpPos.iTop = pcomp->cpPos.iTop;
    if (dwFlags & COMP_ELEM_SIZE_WIDTH)
        pComp->cpPos.dwWidth = pcomp->cpPos.dwWidth;
    if (dwFlags & COMP_ELEM_SIZE_HEIGHT)
        pComp->cpPos.dwHeight = pcomp->cpPos.dwHeight;
    if (dwFlags & COMP_ELEM_POS_ZINDEX)
        pComp->cpPos.izIndex = pcomp->cpPos.izIndex;
    if (dwFlags & COMP_ELEM_FRIENDLYNAME)
        StringCchCopyW(pComp->wszFriendlyName, _countof(pComp->wszFriendlyName), pcomp->wszFriendlyName);
    if (dwFlags & COMP_ELEM_SUBSCRIBEDURL)
        StringCchCopyW(pComp->wszSubscribedURL, _countof(pComp->wszSubscribedURL), pcomp->wszSubscribedURL);
    if (dwFlags & COMP_ELEM_ORIGINAL_CSI)
    {
        pComp->csiOriginal = pcomp->csiOriginal;
        pComp->csiOriginal.dwSize = sizeof(COMPSTATEINFO);
    }
    if (dwFlags & COMP_ELEM_RESTORED_CSI)
    {
        pComp->csiRestored = pcomp->csiRestored;
        pComp->csiRestored.dwSize = sizeof(COMPSTATEINFO);
    }
    if (dwFlags & COMP_ELEM_CURITEMSTATE)
        pComp->dwCurItemState = pcomp->dwCurItemState;

    if (dwFlags & (COMP_ELEM_POS_LEFT | COMP_ELEM_POS_TOP | COMP_ELEM_SIZE_WIDTH | COMP_ELEM_SIZE_HEIGHT))
        PlaceComponent(pComp);

    m_bComponentsDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::RemoveDesktopItem(LPCCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pcomp, dwReserved);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;

    int i = FindComponentBySource(pcomp->wszSource);
    if (i < 0)
        return E_FAIL;

    delete m_Components[i];
    m_Components.RemoveAt(i);
    m_bComponentsDirty = TRUE;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetDesktopItemCount(int *pcItems, DWORD dwReserved)
{
    TRACE("(%p)->(%p 0x%lx)\n", this, pcItems, dwReserved);

    if (!pcItems)
        return E_INVALIDARG;

    *pcItems = m_Components.GetSize();
    return S_OK;
}

static HRESULT CopyComponentOut(const COMPONENT *pSource, LPCOMPONENT pcomp)
{
    DWORD dwSize = pcomp->dwSize;
    CopyMemory(pcomp, pSource, dwSize);
    pcomp->dwSize = dwSize;
    return S_OK;
}

HRESULT WINAPI CActiveDesktop::GetDesktopItem(int nComponent, LPCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%d %p 0x%lx)\n", this, nComponent, pcomp, dwReserved);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;
    if (nComponent < 0 || nComponent >= m_Components.GetSize())
        return E_INVALIDARG;

    return CopyComponentOut(m_Components[nComponent], pcomp);
}

HRESULT WINAPI CActiveDesktop::GetDesktopItemByID(ULONG_PTR dwID, LPCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%Iu %p 0x%lx)\n", this, dwID, pcomp, dwReserved);

    if (!pcomp || !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;

    int i = FindComponentById((DWORD)dwID);
    if (i < 0)
        return E_FAIL;

    return CopyComponentOut(m_Components[i], pcomp);
}

HRESULT WINAPI CActiveDesktop::GetDesktopItemBySource(PCWSTR pwszSource, LPCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%s %p 0x%lx)\n", this, debugstr_w(pwszSource), pcomp, dwReserved);

    if (!pwszSource || !pcomp || !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;

    int i = FindComponentBySource(pwszSource);
    if (i < 0)
        return E_FAIL;

    return CopyComponentOut(m_Components[i], pcomp);
}

HRESULT WINAPI CActiveDesktop::GenerateDesktopItemHtml(PCWSTR pwszFileName, LPCOMPONENT pcomp, DWORD dwReserved)
{
    TRACE("(%p)->(%s %p 0x%lx)\n", this, debugstr_w(pwszFileName), pcomp, dwReserved);

    if (!pwszFileName || !pcomp || !IsValidComponentSize(pcomp->dwSize) || !pcomp->wszSource[0])
        return E_INVALIDARG;

    COMPONENT comp;
    ZeroMemory(&comp, sizeof(comp));
    CopyMemory(&comp, pcomp, pcomp->dwSize);
    comp.dwSize = sizeof(comp);
    comp.cpPos.dwSize = sizeof(comp.cpPos);
    if (pcomp->dwSize == sizeof(IE4COMPONENT))
        comp.dwCurItemState = IS_NORMAL;
    PlaceComponent(&comp);

    /* A page holding just this item, the way it appears on the desktop */
    CStringW Html;
    Html += L"<html>\r\n<head>\r\n";
    Html += L"<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">\r\n";
    Html += L"<title>";
    HtmlEscape(Html, comp.wszFriendlyName[0] ? comp.wszFriendlyName : comp.wszSource);
    Html += L"</title>\r\n</head>\r\n<body>\r\n";
    BuildComponentHtml(Html, &comp);
    Html += L"</body>\r\n</html>\r\n";

    return WriteUtf8File(pwszFileName, Html);
}

HRESULT WINAPI CActiveDesktop::AddUrl(HWND hwnd, PCWSTR pszSource, LPCOMPONENT pcomp, DWORD dwFlags)
{
    TRACE("(%p)->(%p %s %p 0x%lx)\n", this, hwnd, debugstr_w(pszSource), pcomp, dwFlags);

    if (!pszSource || !*pszSource)
        return E_INVALIDARG;
    if (pcomp && !IsValidComponentSize(pcomp->dwSize))
        return E_INVALIDARG;

    COMPONENT comp;
    ZeroMemory(&comp, sizeof(comp));
    if (pcomp)
        CopyMemory(&comp, pcomp, pcomp->dwSize);
    comp.dwSize = sizeof(comp);

    StringCchCopyW(comp.wszSource, _countof(comp.wszSource), pszSource);
    if (!comp.wszSubscribedURL[0])
        StringCchCopyW(comp.wszSubscribedURL, _countof(comp.wszSubscribedURL), pszSource);
    if (!comp.wszFriendlyName[0])
    {
        StringCchCopyW(comp.wszFriendlyName, _countof(comp.wszFriendlyName),
                       PathIsURLW(pszSource) ? pszSource : PathFindFileNameW(pszSource));
    }

    if (!pcomp)
    {
        /* Pictures are shown as such, everything else as a web page */
        PCWSTR pszExt = PathFindExtensionW(pszSource);
        static const PCWSTR s_ImageExts[] = { L".bmp", L".gif", L".jpg", L".jpeg", L".jpe", L".png", L".dib" };
        comp.iComponentType = PathIsURLW(pszSource) ? COMP_TYPE_WEBSITE : COMP_TYPE_HTMLDOC;
        for (UINT i = 0; i < _countof(s_ImageExts); ++i)
        {
            if (!_wcsicmp(pszExt, s_ImageExts[i]))
                comp.iComponentType = COMP_TYPE_PICTURE;
        }
        comp.fChecked = TRUE;
        comp.cpPos.iLeft = COMPONENT_DEFAULT_LEFT;
        comp.cpPos.iTop = COMPONENT_DEFAULT_TOP;
    }

    HRESULT hr;
    if (dwFlags & ADDURL_SILENT)
        hr = AddDesktopItem(&comp, 0);
    else
        hr = AddDesktopItemWithUI(hwnd, &comp, DTI_ADDUI_DEFAULT);
    if (FAILED(hr))
        return hr;

    if (pcomp)
    {
        COMPONENT *pAdded = m_Components[m_Components.GetSize() - 1];
        CopyComponentOut(pAdded, pcomp);
    }
    return S_OK;
}

/***********************************************************************
*   IPropertyBag implementation
*/

HRESULT WINAPI CActiveDesktop::Read(LPCOLESTR pszPropName, VARIANT *pVar, IErrorLog *pErrorLog)
{
    UNIMPLEMENTED;
    return E_NOTIMPL;
}

HRESULT WINAPI CActiveDesktop::Write(LPCOLESTR pszPropName, VARIANT *pVar)
{
    UNIMPLEMENTED;
    return E_NOTIMPL;
}

/***********************************************************************
*   Desktop view support
*/

BOOL SHELL32_GetActiveDesktopHtml(CStringW &Url, CStringW &Content)
{
    CComPtr<IActiveDesktop> pActiveDesktop;
    if (FAILED(ShellObjectCreator<CActiveDesktop>(IID_PPV_ARG(IActiveDesktop, &pActiveDesktop))))
        return FALSE;

    CActiveDesktop *pThis = static_cast<CActiveDesktop *>(pActiveDesktop.p);
    if (!pThis->IsDesktopHtml())
        return FALSE;

    /* Regenerate the page: the items, work area and colours may have changed */
    if (FAILED(pThis->GenerateDesktopHtml(&Content)))
        return FALSE;

    WCHAR szPath[MAX_PATH];
    if (FAILED(SHELL32_GetDesktopHtmlPath(szPath, _countof(szPath))))
        return FALSE;

    SourceToUrl(szPath, Url);
    return TRUE;
}
