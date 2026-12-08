/*
 * PROJECT:     shell32
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Active Desktop web page host of the desktop view
 */

#include "precomp.h"
#include <exdisp.h>
#include <exdispid.h>
#include <mshtmhst.h>
#include "CDesktopHtmlHost.h"

/* From mshtml.h, which does not build as C++ */
EXTERN_C const CLSID CLSID_HTMLDocument;

WINE_DEFAULT_DEBUG_CHANNEL(shell_ad);

CDesktopHtmlHost *CDesktopHtmlHost::s_pThreadHost = NULL;

CDesktopHtmlHost::CDesktopHtmlHost() :
    m_hwndView(NULL),
    m_hwndList(NULL),
    m_hwndBrowser(NULL),
    m_dwEventCookie(0),
    m_bShown(FALSE),
    m_bOwnNavigation(FALSE),
    m_bPaintingBelow(FALSE),
    m_hGetMsgHook(NULL),
    m_hCallWndHook(NULL)
{
}

CDesktopHtmlHost::~CDesktopHtmlHost()
{
    ASSERT(!m_pObject);
}

BOOL CDesktopHtmlHost::IsHtmlEngineAvailable()
{
    /* The HTML document cannot be created without its rendering engine
     * (e.g. Wine Gecko not installed); probe for it rather than showing an
     * empty page. */
    CComPtr<IUnknown> pDocument;
    HRESULT hr = CoCreateInstance(CLSID_HTMLDocument, NULL, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARG(IUnknown, &pDocument));
    if (FAILED(hr))
        WARN("No HTML engine (0x%lx), keeping the classic desktop\n", hr);
    return SUCCEEDED(hr);
}

HRESULT CDesktopHtmlHost::Initialize(HWND hwndView, HWND hwndList, PCWSTR pszUrl, PCWSTR pszContent)
{
    HRESULT hr;
    RECT rc;

    m_hwndView = hwndView;
    m_hwndList = hwndList;
    m_Url = pszUrl;

    hr = CoCreateInstance(CLSID_WebBrowser, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IOleObject, &m_pObject));
    if (FAILED_UNEXPECTEDLY(hr))
        return hr;

    hr = m_pObject->SetClientSite(static_cast<IOleClientSite *>(this));
    if (FAILED_UNEXPECTEDLY(hr))
    {
        Destroy();
        return hr;
    }

    hr = m_pObject->QueryInterface(IID_PPV_ARG(IWebBrowser2, &m_pBrowser));
    if (FAILED_UNEXPECTEDLY(hr))
    {
        Destroy();
        return hr;
    }
    m_pBrowser->put_Silent(VARIANT_TRUE);
    m_pBrowser->put_RegisterAsDropTarget(VARIANT_FALSE);

    ConnectEvents(TRUE);

    ::GetClientRect(m_hwndView, &rc);
    hr = m_pObject->DoVerb(OLEIVERB_INPLACEACTIVATE, NULL, static_cast<IOleClientSite *>(this), 0, m_hwndView, &rc);
    if (FAILED_UNEXPECTEDLY(hr))
    {
        Destroy();
        return hr;
    }

    CComPtr<IOleWindow> pWindow;
    if (SUCCEEDED(m_pObject->QueryInterface(IID_PPV_ARG(IOleWindow, &pWindow))))
        pWindow->GetWindow(&m_hwndBrowser);
    if (!m_hwndBrowser)
    {
        ERR("The browser has no window\n");
        Destroy();
        return E_FAIL;
    }

    /* Keep the page hidden until it is loaded; the classic desktop shows meanwhile */
    ::ShowWindow(m_hwndBrowser, SW_HIDE);
    ::SetWindowPos(m_hwndBrowser, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    m_Content = pszContent;
    Navigate(pszUrl);
    return S_OK;
}

void CDesktopHtmlHost::Update(PCWSTR pszUrl, PCWSTR pszContent)
{
    if (m_Content == pszContent && m_Url == pszUrl)
        return;
    m_Content = pszContent;

    if (m_pBrowser && m_Url == pszUrl)
    {
        /* Same page, new content: reload it from the file */
        CComVariant level(REFRESH_COMPLETELY);
        m_bOwnNavigation = TRUE;
        HRESULT hr = m_pBrowser->Refresh2(&level);
        if (SUCCEEDED(hr))
            return;
        ERR("Refresh2 failed 0x%lx\n", hr);
    }
    Navigate(pszUrl);
}

void CDesktopHtmlHost::Navigate(PCWSTR pszUrl)
{
    if (!m_pBrowser)
        return;

    m_Url = pszUrl;
    CComVariant empty;
    CComBSTR url(pszUrl);
    /* Do not let the desktop show up in the history or cache */
    CComVariant flags(navNoHistory | navNoReadFromCache | navNoWriteToCache);
    m_bOwnNavigation = TRUE;
    HRESULT hr = m_pBrowser->Navigate(url, &flags, &empty, &empty, &empty);
    if (FAILED(hr))
        ERR("Navigate(%S) failed 0x%lx\n", pszUrl, hr);
}

void CDesktopHtmlHost::ConnectEvents(BOOL bConnect)
{
    CComPtr<IConnectionPointContainer> pContainer;
    CComPtr<IConnectionPoint> pPoint;

    if (!m_pBrowser)
        return;
    if (FAILED(m_pBrowser->QueryInterface(IID_PPV_ARG(IConnectionPointContainer, &pContainer))))
        return;
    if (FAILED(pContainer->FindConnectionPoint(DIID_DWebBrowserEvents2, &pPoint)))
        return;

    if (bConnect)
    {
        if (FAILED(pPoint->Advise(static_cast<IDispatch *>(this), &m_dwEventCookie)))
            m_dwEventCookie = 0;
    }
    else if (m_dwEventCookie)
    {
        pPoint->Unadvise(m_dwEventCookie);
        m_dwEventCookie = 0;
    }
}

void CDesktopHtmlHost::Destroy()
{
    if (m_hGetMsgHook)
    {
        UnhookWindowsHookEx(m_hGetMsgHook);
        m_hGetMsgHook = NULL;
    }
    if (m_hCallWndHook)
    {
        UnhookWindowsHookEx(m_hCallWndHook);
        m_hCallWndHook = NULL;
    }
    if (s_pThreadHost == this)
        s_pThreadHost = NULL;

    if (m_bShown && ::IsWindow(m_hwndList))
    {
        /* Back to the classic desktop */
        LONG_PTR ExStyle = ::GetWindowLongPtrW(m_hwndList, GWL_EXSTYLE);
        ::SetWindowLongPtrW(m_hwndList, GWL_EXSTYLE, ExStyle & ~WS_EX_TRANSPARENT);
    }
    m_bShown = FALSE;

    ConnectEvents(FALSE);

    if (m_pObject)
    {
        CComPtr<IOleInPlaceObject> pInPlace;
        if (SUCCEEDED(m_pObject->QueryInterface(IID_PPV_ARG(IOleInPlaceObject, &pInPlace))))
            pInPlace->InPlaceDeactivate();
        m_pObject->Close(OLECLOSE_NOSAVE);
        m_pObject->SetClientSite(NULL);
    }
    m_pBrowser.Release();
    m_pObject.Release();
    m_hwndBrowser = NULL;

    if (::IsWindow(m_hwndView))
        ::RedrawWindow(m_hwndView, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
}

void CDesktopHtmlHost::Resize()
{
    CComPtr<IOleInPlaceObject> pInPlace;
    RECT rc;

    if (!m_pObject || !::GetClientRect(m_hwndView, &rc))
        return;
    if (SUCCEEDED(m_pObject->QueryInterface(IID_PPV_ARG(IOleInPlaceObject, &pInPlace))))
        pInPlace->SetObjectRects(&rc, &rc);
}

BOOL CDesktopHtmlHost::IsBrowserWindow(HWND hwnd) const
{
    return m_hwndBrowser && (hwnd == m_hwndBrowser || ::IsChild(m_hwndBrowser, hwnd));
}

void CDesktopHtmlHost::Show()
{
    if (m_bShown || !m_hwndBrowser)
        return;

    /* An empty document means the page could not be rendered */
    CComPtr<IDispatch> pDocument;
    if (FAILED(m_pBrowser->get_Document(&pDocument)) || !pDocument)
    {
        WARN("The desktop page has no document, keeping the classic desktop\n");
        return;
    }

    TRACE("Showing the Active Desktop page %S\n", (PCWSTR)m_Url);

    BOOL bListHadFocus = (::GetFocus() == m_hwndList);

    /* The icons now draw over the page instead of the wallpaper */
    LONG_PTR ExStyle = ::GetWindowLongPtrW(m_hwndList, GWL_EXSTYLE);
    ::SetWindowLongPtrW(m_hwndList, GWL_EXSTYLE, ExStyle | WS_EX_TRANSPARENT);

    ::SetWindowPos(m_hwndBrowser, HWND_BOTTOM, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    m_bShown = TRUE;

    /* Let the view pick the label colours for the page */
    ::SendMessageW(m_hwndView, WM_SYSCOLORCHANGE, 0, 0);

    if (!s_pThreadHost)
    {
        s_pThreadHost = this;
        m_hGetMsgHook = SetWindowsHookExW(WH_GETMESSAGE, GetMsgHook, NULL, GetCurrentThreadId());
        m_hCallWndHook = SetWindowsHookExW(WH_CALLWNDPROC, CallWndHook, NULL, GetCurrentThreadId());
    }

    /* The page must not take the keyboard from the icons */
    HWND hwndFocus = ::GetFocus();
    if (bListHadFocus || IsBrowserWindow(hwndFocus))
        ::SetFocus(m_hwndList);

    ::RedrawWindow(m_hwndView, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void CDesktopHtmlHost::PaintBelow(HDC hdc)
{
    RECT rc;

    if (!m_bShown || GetClipBox(hdc, &rc) == NULLREGION)
        return;

    /* The list view does not clip the page (WS_EX_TRANSPARENT), so painting the
     * page now puts it below the icons that the list view draws next. */
    ::MapWindowPoints(m_hwndList, m_hwndBrowser, (LPPOINT)&rc, 2);
    m_bPaintingBelow = TRUE;
    ::RedrawWindow(m_hwndBrowser, &rc, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    m_bPaintingBelow = FALSE;
}

void CDesktopHtmlHost::OnBrowserPaint(HWND hwnd)
{
    if (!m_bShown || m_bPaintingBelow || !IsBrowserWindow(hwnd))
        return;

    /* The page is about to paint over the icons in its update region: redraw
     * them (without erasing) right after it. */
    HRGN hrgn = CreateRectRgn(0, 0, 0, 0);
    if (!hrgn)
        return;
    if (GetUpdateRgn(hwnd, hrgn, FALSE) > NULLREGION)
    {
        POINT pt = { 0, 0 };
        ::MapWindowPoints(hwnd, m_hwndList, &pt, 1);
        OffsetRgn(hrgn, pt.x, pt.y);
        ::InvalidateRgn(m_hwndList, hrgn, FALSE);
    }
    DeleteObject(hrgn);
}

LRESULT CALLBACK CDesktopHtmlHost::GetMsgHook(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && wParam == PM_REMOVE && s_pThreadHost)
    {
        MSG *pMsg = (MSG *)lParam;
        if (pMsg->message == WM_PAINT)
            s_pThreadHost->OnBrowserPaint(pMsg->hwnd);
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

LRESULT CALLBACK CDesktopHtmlHost::CallWndHook(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && s_pThreadHost)
    {
        CWPSTRUCT *pMsg = (CWPSTRUCT *)lParam;
        if (pMsg->message == WM_PAINT)
            s_pThreadHost->OnBrowserPaint(pMsg->hwnd);
    }
    return CallNextHookEx(NULL, nCode, wParam, lParam);
}

void CDesktopHtmlHost::OnDocumentComplete()
{
    m_bOwnNavigation = FALSE;
    Show();
}

// *** IOleWindow ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetWindow(HWND *phwnd)
{
    if (!phwnd)
        return E_POINTER;
    *phwnd = m_hwndView;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::ContextSensitiveHelp(BOOL fEnterMode)
{
    return E_NOTIMPL;
}

// *** IOleClientSite ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::SaveObject()
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetMoniker(DWORD dwAssign, DWORD dwWhichMoniker, IMoniker **ppmk)
{
    if (ppmk)
        *ppmk = NULL;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetContainer(IOleContainer **ppContainer)
{
    if (ppContainer)
        *ppContainer = NULL;
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::ShowObject()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnShowWindow(BOOL fShow)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::RequestNewObjectLayout()
{
    return E_NOTIMPL;
}

// *** IOleInPlaceSite ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::CanInPlaceActivate()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnInPlaceActivate()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnUIActivate()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetWindowContext(IOleInPlaceFrame **ppFrame, IOleInPlaceUIWindow **ppDoc,
                                                             LPRECT lprcPosRect, LPRECT lprcClipRect,
                                                             LPOLEINPLACEFRAMEINFO lpFrameInfo)
{
    if (!ppFrame || !ppDoc || !lprcPosRect || !lprcClipRect || !lpFrameInfo)
        return E_POINTER;

    *ppFrame = static_cast<IOleInPlaceFrame *>(this);
    AddRef();
    *ppDoc = NULL;

    ::GetClientRect(m_hwndView, lprcPosRect);
    *lprcClipRect = *lprcPosRect;

    lpFrameInfo->fMDIApp = FALSE;
    lpFrameInfo->hwndFrame = m_hwndView;
    lpFrameInfo->haccel = NULL;
    lpFrameInfo->cAccelEntries = 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::Scroll(SIZE scrollExtant)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnUIDeactivate(BOOL fUndoable)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnInPlaceDeactivate()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::DiscardUndoState()
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::DeactivateAndUndo()
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnPosRectChange(LPCRECT lprcPosRect)
{
    CComPtr<IOleInPlaceObject> pInPlace;
    if (m_pObject && lprcPosRect &&
        SUCCEEDED(m_pObject->QueryInterface(IID_PPV_ARG(IOleInPlaceObject, &pInPlace))))
    {
        pInPlace->SetObjectRects(lprcPosRect, lprcPosRect);
    }
    return S_OK;
}

// *** IOleInPlaceUIWindow ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetBorder(LPRECT lprectBorder)
{
    return INPLACE_E_NOTOOLSPACE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::RequestBorderSpace(LPCBORDERWIDTHS pborderwidths)
{
    return INPLACE_E_NOTOOLSPACE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::SetBorderSpace(LPCBORDERWIDTHS pborderwidths)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::SetActiveObject(IOleInPlaceActiveObject *pActiveObject, LPCOLESTR pszObjName)
{
    return S_OK;
}

// *** IOleInPlaceFrame ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::InsertMenus(HMENU hmenuShared, LPOLEMENUGROUPWIDTHS lpMenuWidths)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::SetMenu(HMENU hmenuShared, HOLEMENU holemenu, HWND hwndActiveObject)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::RemoveMenus(HMENU hmenuShared)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::SetStatusText(LPCOLESTR pszStatusText)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::EnableModeless(BOOL fEnable)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::TranslateAccelerator(LPMSG lpmsg, WORD wID)
{
    return S_FALSE;
}

// *** IDocHostUIHandler ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::ShowContextMenu(DWORD dwID, POINT *ppt, IUnknown *pcmdtReserved, IDispatch *pdispReserved)
{
    /* The desktop has its own context menu */
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetHostInfo(DOCHOSTUIINFO *pInfo)
{
    if (!pInfo || pInfo->cbSize < sizeof(*pInfo))
        return E_INVALIDARG;
    pInfo->dwFlags = DOCHOSTUIFLAG_NO3DBORDER | DOCHOSTUIFLAG_SCROLL_NO | DOCHOSTUIFLAG_DIALOG |
                     DOCHOSTUIFLAG_DISABLE_HELP_MENU | DOCHOSTUIFLAG_OPENNEWWIN;
    pInfo->dwDoubleClick = DOCHOSTUIDBLCLK_DEFAULT;
    pInfo->pchHostCss = NULL;
    pInfo->pchHostNS = NULL;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::ShowUI(DWORD dwID, IOleInPlaceActiveObject *pActiveObject, IOleCommandTarget *pCommandTarget,
                                                   IOleInPlaceFrame *pFrame, IOleInPlaceUIWindow *pDoc)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::HideUI()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::UpdateUI()
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnDocWindowActivate(BOOL fActivate)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::OnFrameWindowActivate(BOOL fActivate)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::ResizeBorder(LPCRECT prcBorder, IOleInPlaceUIWindow *pUIWindow, BOOL fRameWindow)
{
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::TranslateAccelerator(LPMSG lpMsg, const GUID *pguidCmdGroup, DWORD nCmdID)
{
    return S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetOptionKeyPath(LPOLESTR *pchKey, DWORD dw)
{
    if (pchKey)
        *pchKey = NULL;
    return S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetDropTarget(IDropTarget *pDropTarget, IDropTarget **ppDropTarget)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetExternal(IDispatch **ppDispatch)
{
    if (ppDispatch)
        *ppDispatch = NULL;
    return S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::TranslateUrl(DWORD dwTranslate, LPWSTR pchURLIn, LPWSTR *ppchURLOut)
{
    if (ppchURLOut)
        *ppchURLOut = NULL;
    return S_FALSE;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::FilterDataObject(IDataObject *pDO, IDataObject **ppDORet)
{
    if (ppDORet)
        *ppDORet = NULL;
    return S_FALSE;
}

// *** IDispatch (DWebBrowserEvents2) ***
HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetTypeInfoCount(UINT *pctinfo)
{
    if (pctinfo)
        *pctinfo = 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetTypeInfo(UINT iTInfo, LCID lcid, ITypeInfo **ppTInfo)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::GetIDsOfNames(REFIID riid, LPOLESTR *rgszNames, UINT cNames, LCID lcid, DISPID *rgDispId)
{
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE CDesktopHtmlHost::Invoke(DISPID dispIdMember, REFIID riid, LCID lcid, WORD wFlags, DISPPARAMS *pDispParams,
                                                   VARIANT *pVarResult, EXCEPINFO *pExcepInfo, UINT *puArgErr)
{
    switch (dispIdMember)
    {
        case DISPID_DOCUMENTCOMPLETE:
        {
            /* Arguments are in reverse order: (pDisp, URL) */
            if (!pDispParams || pDispParams->cArgs < 2 || V_VT(&pDispParams->rgvarg[1]) != VT_DISPATCH)
                break;
            CComPtr<IUnknown> pFrame, pTop;
            IDispatch *pDisp = V_DISPATCH(&pDispParams->rgvarg[1]);
            if (pDisp && m_pBrowser &&
                SUCCEEDED(pDisp->QueryInterface(IID_PPV_ARG(IUnknown, &pFrame))) &&
                SUCCEEDED(m_pBrowser->QueryInterface(IID_PPV_ARG(IUnknown, &pTop))) &&
                pFrame == pTop)
            {
                OnDocumentComplete();
            }
            break;
        }

        case DISPID_BEFORENAVIGATE2:
        {
            /* (pDisp, URL, Flags, TargetFrameName, PostData, Headers, Cancel)
             * Links followed on the desktop page open in a browser window,
             * the desktop itself stays on its page. */
            if (!pDispParams || pDispParams->cArgs < 7 || !m_bShown || m_bOwnNavigation)
                break;
            VARIANT *pvarDisp = &pDispParams->rgvarg[6];
            VARIANT *pvarUrl = &pDispParams->rgvarg[5];
            VARIANT *pvarCancel = &pDispParams->rgvarg[0];
            if (V_VT(pvarDisp) != VT_DISPATCH || !(V_VT(pvarCancel) & VT_BYREF))
                break;

            CComPtr<IUnknown> pFrame, pTop;
            if (!V_DISPATCH(pvarDisp) ||
                FAILED(V_DISPATCH(pvarDisp)->QueryInterface(IID_PPV_ARG(IUnknown, &pFrame))) ||
                FAILED(m_pBrowser->QueryInterface(IID_PPV_ARG(IUnknown, &pTop))) ||
                pFrame != pTop)
            {
                break; /* Frames of the page (wallpaper, desktop items) navigate in place */
            }

            PCWSTR pszUrl = NULL;
            if (V_VT(pvarUrl) == (VT_BYREF | VT_VARIANT) && V_VT(V_VARIANTREF(pvarUrl)) == VT_BSTR)
                pszUrl = V_BSTR(V_VARIANTREF(pvarUrl));
            else if (V_VT(pvarUrl) == VT_BSTR)
                pszUrl = V_BSTR(pvarUrl);
            if (!pszUrl || !_wcsicmp(pszUrl, m_Url))
                break;

            *V_BOOLREF(pvarCancel) = VARIANT_TRUE;

            /* Not from within the event: the page is busy navigating */
            SHELLEXECUTEINFOW sei = { sizeof(sei) };
            sei.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
            sei.hwnd = m_hwndView;
            sei.lpFile = pszUrl;
            sei.nShow = SW_SHOWNORMAL;
            ShellExecuteExW(&sei);
            break;
        }
    }
    return S_OK;
}
