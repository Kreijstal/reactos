/*
 * PROJECT:     shell32
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Active Desktop web page host of the desktop view
 */

#pragma once

/*
 * Hosts the WebBrowser control that renders the Active Desktop page behind
 * the icons of the desktop list view.
 *
 * Layout: the browser window is a child of the desktop SHELLDLL_DefView,
 * at the bottom of the z-order; the list view stays on top of it, so all
 * mouse and keyboard input keeps reaching the icons (click, drag, marquee,
 * rename, context menus). The list view is made WS_EX_TRANSPARENT and has
 * no background brush, so the window manager neither clips the browser
 * below it nor paints over it: whenever the list view erases, the browser
 * is painted first under that area, and whenever the browser paints on its
 * own (animations, loading), the icons above the painted area are redrawn.
 */
class CDesktopHtmlHost :
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IOleClientSite,
    public IOleInPlaceSite,
    public IOleInPlaceFrame,
    public IDocHostUIHandler,
    public IDispatch
{
private:
    HWND m_hwndView;
    HWND m_hwndList;
    HWND m_hwndBrowser;
    CComPtr<IOleObject> m_pObject;
    CComPtr<IWebBrowser2> m_pBrowser;
    DWORD m_dwEventCookie;
    CStringW m_Url;
    CStringW m_Content;
    BOOL m_bShown;
    BOOL m_bOwnNavigation;
    BOOL m_bPaintingBelow;
    HHOOK m_hGetMsgHook;
    HHOOK m_hCallWndHook;

    static CDesktopHtmlHost *s_pThreadHost;
    static LRESULT CALLBACK GetMsgHook(int nCode, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK CallWndHook(int nCode, WPARAM wParam, LPARAM lParam);

    BOOL IsBrowserWindow(HWND hwnd) const;
    void OnBrowserPaint(HWND hwnd);
    void OnDocumentComplete();
    void Show();
    void ConnectEvents(BOOL bConnect);

public:
    CDesktopHtmlHost();
    ~CDesktopHtmlHost();

    /* Whether HTML rendering is available at all (the HTML engine loads) */
    static BOOL IsHtmlEngineAvailable();

    HRESULT Initialize(HWND hwndView, HWND hwndList, PCWSTR pszUrl, PCWSTR pszContent);
    /* Loads the page again when its content is not the one shown */
    void Update(PCWSTR pszUrl, PCWSTR pszContent);
    void Navigate(PCWSTR pszUrl);
    void Destroy();
    void Resize();

    /* TRUE once the page is loaded and shown behind the icons */
    BOOL IsShown() const { return m_bShown; }

    /* Paints the page below the list view area clipped by hdc (a DC of the list view) */
    void PaintBelow(HDC hdc);

    // *** IOleWindow ***
    STDMETHOD(GetWindow)(HWND *phwnd) override;
    STDMETHOD(ContextSensitiveHelp)(BOOL fEnterMode) override;

    // *** IOleClientSite ***
    STDMETHOD(SaveObject)() override;
    STDMETHOD(GetMoniker)(DWORD dwAssign, DWORD dwWhichMoniker, IMoniker **ppmk) override;
    STDMETHOD(GetContainer)(IOleContainer **ppContainer) override;
    STDMETHOD(ShowObject)() override;
    STDMETHOD(OnShowWindow)(BOOL fShow) override;
    STDMETHOD(RequestNewObjectLayout)() override;

    // *** IOleInPlaceSite ***
    STDMETHOD(CanInPlaceActivate)() override;
    STDMETHOD(OnInPlaceActivate)() override;
    STDMETHOD(OnUIActivate)() override;
    STDMETHOD(GetWindowContext)(IOleInPlaceFrame **ppFrame, IOleInPlaceUIWindow **ppDoc,
                                LPRECT lprcPosRect, LPRECT lprcClipRect,
                                LPOLEINPLACEFRAMEINFO lpFrameInfo) override;
    STDMETHOD(Scroll)(SIZE scrollExtant) override;
    STDMETHOD(OnUIDeactivate)(BOOL fUndoable) override;
    STDMETHOD(OnInPlaceDeactivate)() override;
    STDMETHOD(DiscardUndoState)() override;
    STDMETHOD(DeactivateAndUndo)() override;
    STDMETHOD(OnPosRectChange)(LPCRECT lprcPosRect) override;

    // *** IOleInPlaceUIWindow ***
    STDMETHOD(GetBorder)(LPRECT lprectBorder) override;
    STDMETHOD(RequestBorderSpace)(LPCBORDERWIDTHS pborderwidths) override;
    STDMETHOD(SetBorderSpace)(LPCBORDERWIDTHS pborderwidths) override;
    STDMETHOD(SetActiveObject)(IOleInPlaceActiveObject *pActiveObject, LPCOLESTR pszObjName) override;

    // *** IOleInPlaceFrame ***
    STDMETHOD(InsertMenus)(HMENU hmenuShared, LPOLEMENUGROUPWIDTHS lpMenuWidths) override;
    STDMETHOD(SetMenu)(HMENU hmenuShared, HOLEMENU holemenu, HWND hwndActiveObject) override;
    STDMETHOD(RemoveMenus)(HMENU hmenuShared) override;
    STDMETHOD(SetStatusText)(LPCOLESTR pszStatusText) override;
    STDMETHOD(EnableModeless)(BOOL fEnable) override;
    STDMETHOD(TranslateAccelerator)(LPMSG lpmsg, WORD wID) override;

    // *** IDocHostUIHandler ***
    STDMETHOD(ShowContextMenu)(DWORD dwID, POINT *ppt, IUnknown *pcmdtReserved, IDispatch *pdispReserved) override;
    STDMETHOD(GetHostInfo)(DOCHOSTUIINFO *pInfo) override;
    STDMETHOD(ShowUI)(DWORD dwID, IOleInPlaceActiveObject *pActiveObject, IOleCommandTarget *pCommandTarget,
                      IOleInPlaceFrame *pFrame, IOleInPlaceUIWindow *pDoc) override;
    STDMETHOD(HideUI)() override;
    STDMETHOD(UpdateUI)() override;
    STDMETHOD(OnDocWindowActivate)(BOOL fActivate) override;
    STDMETHOD(OnFrameWindowActivate)(BOOL fActivate) override;
    STDMETHOD(ResizeBorder)(LPCRECT prcBorder, IOleInPlaceUIWindow *pUIWindow, BOOL fRameWindow) override;
    STDMETHOD(TranslateAccelerator)(LPMSG lpMsg, const GUID *pguidCmdGroup, DWORD nCmdID) override;
    STDMETHOD(GetOptionKeyPath)(LPOLESTR *pchKey, DWORD dw) override;
    STDMETHOD(GetDropTarget)(IDropTarget *pDropTarget, IDropTarget **ppDropTarget) override;
    STDMETHOD(GetExternal)(IDispatch **ppDispatch) override;
    STDMETHOD(TranslateUrl)(DWORD dwTranslate, LPWSTR pchURLIn, LPWSTR *ppchURLOut) override;
    STDMETHOD(FilterDataObject)(IDataObject *pDO, IDataObject **ppDORet) override;

    // *** IDispatch (DWebBrowserEvents2) ***
    STDMETHOD(GetTypeInfoCount)(UINT *pctinfo) override;
    STDMETHOD(GetTypeInfo)(UINT iTInfo, LCID lcid, ITypeInfo **ppTInfo) override;
    STDMETHOD(GetIDsOfNames)(REFIID riid, LPOLESTR *rgszNames, UINT cNames, LCID lcid, DISPID *rgDispId) override;
    STDMETHOD(Invoke)(DISPID dispIdMember, REFIID riid, LCID lcid, WORD wFlags, DISPPARAMS *pDispParams,
                      VARIANT *pVarResult, EXCEPINFO *pExcepInfo, UINT *puArgErr) override;

BEGIN_COM_MAP(CDesktopHtmlHost)
    COM_INTERFACE_ENTRY_IID(IID_IOleClientSite, IOleClientSite)
    COM_INTERFACE_ENTRY_IID(IID_IOleWindow, IOleInPlaceSite)
    COM_INTERFACE_ENTRY_IID(IID_IOleInPlaceSite, IOleInPlaceSite)
    COM_INTERFACE_ENTRY_IID(IID_IOleInPlaceUIWindow, IOleInPlaceFrame)
    COM_INTERFACE_ENTRY_IID(IID_IOleInPlaceFrame, IOleInPlaceFrame)
    COM_INTERFACE_ENTRY_IID(IID_IDocHostUIHandler, IDocHostUIHandler)
    COM_INTERFACE_ENTRY_IID(DIID_DWebBrowserEvents2, IDispatch)
    COM_INTERFACE_ENTRY_IID(IID_IDispatch, IDispatch)
END_COM_MAP()
};
