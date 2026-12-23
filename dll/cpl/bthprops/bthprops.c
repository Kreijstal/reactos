/*
 * PROJECT:     ReactOS Bluetooth Control Panel
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Control Panel entry point of bthprops.cpl
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <stdarg.h>
#include <stdlib.h>

#define WIN32_NO_STATUS

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winnls.h>
#include <winuser.h>
#include <commctrl.h>
#include <prsht.h>
#include <cpl.h>
#include <strsafe.h>

#include <bthsdpdef.h>
#include <bluetoothapis.h>
#include <winioctl.h>
#include <bthioctl.h>

#include "resource.h"

static HINSTANCE hApplet = NULL;

/*
 * Returns TRUE when at least one local Bluetooth radio is present.
 *
 * Windows only surfaces the Bluetooth applet when the machine actually has a
 * Bluetooth radio, so we do the same instead of always advertising an applet
 * that cannot possibly do anything useful.
 */
static BOOL
HasBluetoothRadio(VOID)
{
    BLUETOOTH_FIND_RADIO_PARAMS FindParams;
    HBLUETOOTH_RADIO_FIND hFind;
    HANDLE hRadio = NULL;

    ZeroMemory(&FindParams, sizeof(FindParams));
    FindParams.dwSize = sizeof(FindParams);

    hFind = BluetoothFindFirstRadio(&FindParams, &hRadio);
    if (hFind == NULL)
        return FALSE;

    if (hRadio != NULL)
        CloseHandle(hRadio);

    BluetoothFindRadioClose(hFind);
    return TRUE;
}

static VOID
FormatBluetoothAddress(
    const BLUETOOTH_ADDRESS *pAddress,
    PWSTR pszBuffer,
    SIZE_T cchBuffer)
{
    StringCchPrintfW(pszBuffer, cchBuffer,
                     L"%02X:%02X:%02X:%02X:%02X:%02X",
                     pAddress->rgBytes[5], pAddress->rgBytes[4],
                     pAddress->rgBytes[3], pAddress->rgBytes[2],
                     pAddress->rgBytes[1], pAddress->rgBytes[0]);
}

#define WM_SEARCH_DONE      (WM_APP + 1)
#define WM_PAIR_DONE        (WM_APP + 2)
#define SEARCH_TIMEOUT      8   /* in units of 1.28 seconds */
#define MAX_RADIOS          8

typedef struct _DEVICE_ITEM
{
    BLUETOOTH_ADDRESS Address;
    ULONG Radio;
    BOOL Paired;
    WCHAR Name[BLUETOOTH_MAX_NAME_SIZE];
} DEVICE_ITEM, *PDEVICE_ITEM;

typedef struct _DEVICES_PAGE
{
    LONG References;            /* The page, and the thread that works for it */
    HWND hwndDlg;
    HANDLE Radios[MAX_RADIOS];
    ULONG RadioCount;
    BOOL Busy;
    HWND volatile hwndCode;    /* Asks for the code of the device */
    DEVICE_ITEM Pairing;
} DEVICES_PAGE, *PDEVICES_PAGE;

typedef struct _CODE_DIALOG
{
    PDEVICES_PAGE Page;
    PCWSTR Text;
    WCHAR Code[7];
} CODE_DIALOG, *PCODE_DIALOG;

/* FreeBT's bluetoothapis.dll does not have these */
static DWORD (WINAPI *pBluetoothAuthenticateDeviceEx)(HWND, HANDLE, BLUETOOTH_DEVICE_INFO *,
                                                      BLUETOOTH_OOB_DATA_INFO *, AUTHENTICATION_REQUIREMENTS);
static DWORD (WINAPI *pBluetoothSendAuthenticationResponseEx)(HANDLE, BLUETOOTH_AUTHENTICATE_RESPONSE *);
static DWORD (WINAPI *pBluetoothRemoveDevice)(BLUETOOTH_ADDRESS *);

static VOID
FormatText(
    PWSTR pszBuffer,
    DWORD cchBuffer,
    UINT uId,
    PCWSTR pszName,
    ULONG Number)
{
    WCHAR szFormat[256];
    DWORD_PTR Arguments[2] = { (DWORD_PTR)pszName, Number };

    pszBuffer[0] = UNICODE_NULL;
    LoadStringW(hApplet, uId, szFormat, ARRAYSIZE(szFormat));
    FormatMessageW(FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_ARGUMENT_ARRAY,
                   szFormat, 0, 0, pszBuffer, cchBuffer, (va_list *)Arguments);
}

static VOID
OpenRadios(
    PDEVICES_PAGE Page)
{
    BLUETOOTH_FIND_RADIO_PARAMS FindParams = { sizeof(FindParams) };
    HBLUETOOTH_RADIO_FIND hFind;

    hFind = BluetoothFindFirstRadio(&FindParams, &Page->Radios[0]);
    if (hFind == NULL)
        return;
    do
    {
        Page->RadioCount++;
    } while (Page->RadioCount < MAX_RADIOS &&
             BluetoothFindNextRadio(hFind, &Page->Radios[Page->RadioCount]));
    BluetoothFindRadioClose(hFind);
}

static VOID
ReleasePage(
    PDEVICES_PAGE Page)
{
    if (InterlockedDecrement(&Page->References))
        return;
    while (Page->RadioCount)
        CloseHandle(Page->Radios[--Page->RadioCount]);
    HeapFree(GetProcessHeap(), 0, Page);
}

static VOID
InitDeviceListColumns(
    HWND hwndList)
{
    static const struct { UINT uId; INT Percent; } Columns[] =
    {
        { IDS_COLUMN_DEVICE, 45 }, { IDS_COLUMN_ADDRESS, 33 }, { IDS_COLUMN_STATE, 22 }
    };
    LVCOLUMNW Column;
    WCHAR szText[64];
    RECT rc;
    INT cxClient, i;

    GetClientRect(hwndList, &rc);
    cxClient = rc.right - rc.left - GetSystemMetrics(SM_CXVSCROLL);
    if (cxClient < 100)
        cxClient = 100;

    ZeroMemory(&Column, sizeof(Column));
    Column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    Column.pszText = szText;

    for (i = 0; i < ARRAYSIZE(Columns); i++)
    {
        LoadStringW(hApplet, Columns[i].uId, szText, ARRAYSIZE(szText));
        Column.iSubItem = i;
        Column.cx = cxClient * Columns[i].Percent / 100;
        SendMessageW(hwndList, LVM_INSERTCOLUMNW, i, (LPARAM)&Column);
    }
}

static VOID
AddDevice(
    HWND hwndList,
    ULONG Radio,
    const BTH_DEVICE_INFO *Info)
{
    PDEVICE_ITEM Device;
    WCHAR szText[64];
    LVITEMW Item;
    INT iItem;

    if (!(Info->flags & BDIF_ADDRESS))
        return;
    Device = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Device));
    if (Device == NULL)
        return;
    Device->Address.ullLong = Info->address;
    Device->Radio = Radio;
    Device->Paired = (Info->flags & (BDIF_PAIRED | BDIF_LE_PAIRED)) != 0;
    if (!(Info->flags & BDIF_NAME) ||
        !MultiByteToWideChar(CP_UTF8, 0, Info->name, -1, Device->Name, ARRAYSIZE(Device->Name)) ||
        !Device->Name[0])
    {
        LoadStringW(hApplet, IDS_NO_NAME, Device->Name, ARRAYSIZE(Device->Name));
    }

    ZeroMemory(&Item, sizeof(Item));
    Item.mask = LVIF_TEXT | LVIF_PARAM;
    Item.iItem = MAXLONG;
    Item.pszText = Device->Name;
    Item.lParam = (LPARAM)Device;
    iItem = (INT)SendMessageW(hwndList, LVM_INSERTITEMW, 0, (LPARAM)&Item);
    if (iItem == -1)
    {
        HeapFree(GetProcessHeap(), 0, Device);
        return;
    }

    FormatBluetoothAddress(&Device->Address, szText, ARRAYSIZE(szText));
    Item.iSubItem = 1;
    Item.pszText = szText;
    SendMessageW(hwndList, LVM_SETITEMTEXTW, iItem, (LPARAM)&Item);

    szText[0] = UNICODE_NULL;
    if (Info->flags & (BDIF_CONNECTED | BDIF_LE_CONNECTED))
        LoadStringW(hApplet, IDS_STATE_CONNECTED, szText, ARRAYSIZE(szText));
    else if (Device->Paired)
        LoadStringW(hApplet, IDS_STATE_PAIRED, szText, ARRAYSIZE(szText));
    Item.iSubItem = 2;
    SendMessageW(hwndList, LVM_SETITEMTEXTW, iItem, (LPARAM)&Item);
}

/*
 * BluetoothFindFirstDevice does not return devices that have Bluetooth Low
 * Energy only, so this asks the radios.
 */
static VOID
FillDeviceList(
    PDEVICES_PAGE Page)
{
    HWND hwndList = GetDlgItem(Page->hwndDlg, IDC_DEVICELIST);
    PBTH_DEVICE_INFO_LIST List;
    ULONG Radio, i, Room;
    DWORD Size;

    SendMessageW(hwndList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(hwndList, LVM_DELETEALLITEMS, 0, 0);
    for (Radio = 0; Radio < Page->RadioCount; Radio++)
    {
        for (Room = 32;;)
        {
            Size = FIELD_OFFSET(BTH_DEVICE_INFO_LIST, deviceList) + Room * sizeof(BTH_DEVICE_INFO);
            List = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
            if (List == NULL)
                break;
            if (!DeviceIoControl(Page->Radios[Radio], IOCTL_BTH_GET_DEVICE_INFO, NULL, 0, List, Size, &Size, NULL))
                List->numOfDevices = 0;
            if (List->numOfDevices <= Room)
                break;
            Room = List->numOfDevices + 8;
            HeapFree(GetProcessHeap(), 0, List);
        }
        if (List == NULL)
            break;
        for (i = 0; i < List->numOfDevices; i++)
            AddDevice(hwndList, Radio, &List->deviceList[i]);
        HeapFree(GetProcessHeap(), 0, List);
    }
    SendMessageW(hwndList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hwndList, NULL, TRUE);
}

static PDEVICE_ITEM
GetSelectedDevice(
    PDEVICES_PAGE Page)
{
    HWND hwndList = GetDlgItem(Page->hwndDlg, IDC_DEVICELIST);
    LVITEMW Item;

    ZeroMemory(&Item, sizeof(Item));
    Item.mask = LVIF_PARAM;
    Item.iItem = (INT)SendMessageW(hwndList, LVM_GETNEXTITEM, -1, LVNI_SELECTED);
    if (Item.iItem == -1 || !SendMessageW(hwndList, LVM_GETITEMW, 0, (LPARAM)&Item))
        return NULL;
    return (PDEVICE_ITEM)Item.lParam;
}

static VOID
UpdateButtons(
    PDEVICES_PAGE Page)
{
    PDEVICE_ITEM Device = GetSelectedDevice(Page);

    EnableWindow(GetDlgItem(Page->hwndDlg, IDC_SEARCH), !Page->Busy && Page->RadioCount);
    EnableWindow(GetDlgItem(Page->hwndDlg, IDC_PAIR),
                 !Page->Busy && Device && !Device->Paired &&
                 pBluetoothAuthenticateDeviceEx && pBluetoothSendAuthenticationResponseEx);
    EnableWindow(GetDlgItem(Page->hwndDlg, IDC_REMOVE),
                 !Page->Busy && Device && Device->Paired && pBluetoothRemoveDevice);
}

static DWORD WINAPI
SearchThread(
    PVOID Parameter)
{
    PDEVICES_PAGE Page = Parameter;
    BLUETOOTH_DEVICE_SEARCH_PARAMS SearchParams = { sizeof(SearchParams) };
    BLUETOOTH_DEVICE_INFO DeviceInfo = { sizeof(DeviceInfo) };
    HBLUETOOTH_DEVICE_FIND hFind;

    SearchParams.fReturnUnknown = TRUE;
    SearchParams.fIssueInquiry = TRUE;
    SearchParams.cTimeoutMultiplier = SEARCH_TIMEOUT;
    hFind = BluetoothFindFirstDevice(&SearchParams, &DeviceInfo);
    if (hFind)
        BluetoothFindDeviceClose(hFind);
    PostMessageW(Page->hwndDlg, WM_SEARCH_DONE, 0, 0);
    ReleasePage(Page);
    return 0;
}

static INT_PTR CALLBACK
CodeDialogProc(
    HWND hwndDlg,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam)
{
    PCODE_DIALOG Dialog = (PCODE_DIALOG)GetWindowLongPtrW(hwndDlg, DWLP_USER);
    HWND hwndCode;

    switch (uMsg)
    {
        case WM_INITDIALOG:
            Dialog = (PCODE_DIALOG)lParam;
            SetWindowLongPtrW(hwndDlg, DWLP_USER, lParam);
            SetDlgItemTextW(hwndDlg, IDC_CODE_HINT, Dialog->Text);
            hwndCode = GetDlgItem(hwndDlg, IDC_CODE);
            SendMessageW(hwndCode, EM_LIMITTEXT, ARRAYSIZE(Dialog->Code) - 1, 0);
            Dialog->Page->hwndCode = hwndDlg;
            SetForegroundWindow(hwndDlg);
            return TRUE;

        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK)
            {
                if (GetDlgItemTextW(hwndDlg, IDC_CODE, Dialog->Code, ARRAYSIZE(Dialog->Code)))
                    EndDialog(hwndDlg, TRUE);
            }
            else if (LOWORD(wParam) == IDCANCEL)
            {
                EndDialog(hwndDlg, FALSE);
            }
            return TRUE;

        case WM_DESTROY:
            Dialog->Page->hwndCode = NULL;
            break;
    }
    return FALSE;
}

/* The device wants to know if the user agrees, or the code of the device */
static BOOL CALLBACK
AuthenticationCallback(
    LPVOID Parameter,
    PBLUETOOTH_AUTHENTICATION_CALLBACK_PARAMS Params)
{
    PDEVICES_PAGE Page = Parameter;
    BLUETOOTH_AUTHENTICATE_RESPONSE Response;
    CODE_DIALOG Dialog;
    WCHAR szText[BLUETOOTH_MAX_NAME_SIZE + 128], szTitle[64];
    HANDLE hRadio = Page->Radios[Page->Pairing.Radio];
    BOOL Accept = FALSE;

    /* The answer may come after the pairing has ended */
    InterlockedIncrement(&Page->References);
    LoadStringW(hApplet, IDS_CPLNAME, szTitle, ARRAYSIZE(szTitle));
    ZeroMemory(&Response, sizeof(Response));
    ZeroMemory(&Dialog, sizeof(Dialog));
    Dialog.Page = Page;
    Dialog.Text = szText;
    Response.bthAddressRemote = Params->deviceInfo.Address;
    Response.authMethod = Params->authenticationMethod;

    switch (Params->authenticationMethod)
    {
        case BLUETOOTH_AUTHENTICATION_METHOD_NUMERIC_COMPARISON:
            FormatText(szText, ARRAYSIZE(szText), IDS_COMPARE, Page->Pairing.Name, Params->Numeric_Value);
            Accept = MessageBoxW(Page->hwndDlg, szText, szTitle, MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES;
            Response.numericCompInfo.NumericValue = Params->Numeric_Value;
            break;

        case BLUETOOTH_AUTHENTICATION_METHOD_PASSKEY_NOTIFICATION:
            FormatText(szText, ARRAYSIZE(szText), IDS_TYPE_PASSKEY, Page->Pairing.Name, Params->Passkey);
            SetDlgItemTextW(Page->hwndDlg, IDC_STATUS, szText);
            ReleasePage(Page);
            return TRUE;

        case BLUETOOTH_AUTHENTICATION_METHOD_PASSKEY:
            FormatText(szText, ARRAYSIZE(szText), IDS_ENTER_PASSKEY, Page->Pairing.Name, 0);
            Accept = DialogBoxParamW(hApplet, MAKEINTRESOURCEW(IDD_CODE), Page->hwndDlg, CodeDialogProc, (LPARAM)&Dialog) == TRUE;
            Response.passkeyInfo.passkey = wcstoul(Dialog.Code, NULL, 10);
            break;

        default:
            break;
    }
    Response.negativeResponse = !Accept;
    pBluetoothSendAuthenticationResponseEx(hRadio, &Response);
    ReleasePage(Page);
    return TRUE;
}

static DWORD WINAPI
PairThread(
    PVOID Parameter)
{
    PDEVICES_PAGE Page = Parameter;
    HBLUETOOTH_AUTHENTICATION_REGISTRATION hRegistration;
    HWND hwndCode;
    BLUETOOTH_DEVICE_INFO DeviceInfo = { sizeof(DeviceInfo) };
    DWORD Error;

    DeviceInfo.Address = Page->Pairing.Address;
    Error = BluetoothRegisterForAuthenticationEx(&DeviceInfo, &hRegistration, AuthenticationCallback, Page);
    if (Error == ERROR_SUCCESS)
    {
        Error = pBluetoothAuthenticateDeviceEx(Page->hwndDlg, Page->Radios[Page->Pairing.Radio], &DeviceInfo, NULL,
                                               MITMProtectionNotRequiredBonding);
        /* The device does not wait for a code any more */
        hwndCode = Page->hwndCode;
        if (hwndCode)
            PostMessageW(hwndCode, WM_COMMAND, IDCANCEL, 0);
        BluetoothUnregisterAuthentication(hRegistration);
    }
    PostMessageW(Page->hwndDlg, WM_PAIR_DONE, Error, 0);
    ReleasePage(Page);
    return 0;
}

static VOID
StartWork(
    PDEVICES_PAGE Page,
    LPTHREAD_START_ROUTINE Routine)
{
    HANDLE hThread;

    InterlockedIncrement(&Page->References);
    Page->Busy = TRUE;
    hThread = CreateThread(NULL, 0, Routine, Page, 0, NULL);
    if (hThread == NULL)
    {
        Page->Busy = FALSE;
        ReleasePage(Page);
    }
    else
    {
        CloseHandle(hThread);
    }
    UpdateButtons(Page);
}

static VOID
OnCommand(
    PDEVICES_PAGE Page,
    WORD Id)
{
    WCHAR szText[BLUETOOTH_MAX_NAME_SIZE + 128], szTitle[64];
    PDEVICE_ITEM Device = GetSelectedDevice(Page);

    if (Page->Busy)
        return;
    switch (Id)
    {
        case IDC_SEARCH:
            LoadStringW(hApplet, IDS_SEARCHING, szText, ARRAYSIZE(szText));
            SetDlgItemTextW(Page->hwndDlg, IDC_STATUS, szText);
            StartWork(Page, SearchThread);
            break;

        case IDC_PAIR:
            if (Device == NULL || Device->Paired)
                break;
            Page->Pairing = *Device;
            FormatText(szText, ARRAYSIZE(szText), IDS_PAIRING, Device->Name, 0);
            SetDlgItemTextW(Page->hwndDlg, IDC_STATUS, szText);
            StartWork(Page, PairThread);
            break;

        case IDC_REMOVE:
            if (Device == NULL || !Device->Paired)
                break;
            LoadStringW(hApplet, IDS_CPLNAME, szTitle, ARRAYSIZE(szTitle));
            FormatText(szText, ARRAYSIZE(szText), IDS_CONFIRM_REMOVE, Device->Name, 0);
            if (MessageBoxW(Page->hwndDlg, szText, szTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
                break;
            pBluetoothRemoveDevice(&Device->Address);
            SetDlgItemTextW(Page->hwndDlg, IDC_STATUS, L"");
            FillDeviceList(Page);
            UpdateButtons(Page);
            break;
    }
}

static INT_PTR CALLBACK
DevicesPageProc(
    HWND hwndDlg,
    UINT uMsg,
    WPARAM wParam,
    LPARAM lParam)
{
    PDEVICES_PAGE Page = (PDEVICES_PAGE)GetWindowLongPtrW(hwndDlg, DWLP_USER);
    WCHAR szText[BLUETOOTH_MAX_NAME_SIZE + 128];
    HMODULE hBluetoothApis;
    HWND hwndList;

    if (uMsg != WM_INITDIALOG && Page == NULL)
        return FALSE;

    switch (uMsg)
    {
        case WM_INITDIALOG:
            Page = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Page));
            if (Page == NULL)
                return TRUE;
            Page->References = 1;
            Page->hwndDlg = hwndDlg;
            SetWindowLongPtrW(hwndDlg, DWLP_USER, (LONG_PTR)Page);

            hBluetoothApis = GetModuleHandleW(L"bluetoothapis.dll");
            pBluetoothAuthenticateDeviceEx = (PVOID)GetProcAddress(hBluetoothApis, "BluetoothAuthenticateDeviceEx");
            pBluetoothSendAuthenticationResponseEx =
                (PVOID)GetProcAddress(hBluetoothApis, "BluetoothSendAuthenticationResponseEx");
            pBluetoothRemoveDevice = (PVOID)GetProcAddress(hBluetoothApis, "BluetoothRemoveDevice");

            hwndList = GetDlgItem(hwndDlg, IDC_DEVICELIST);
            SendMessageW(hwndList, LVM_SETEXTENDEDLISTVIEWSTYLE,
                         LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
            InitDeviceListColumns(hwndList);
            OpenRadios(Page);
            FillDeviceList(Page);
            UpdateButtons(Page);
            return TRUE;

        case WM_COMMAND:
            if (HIWORD(wParam) == BN_CLICKED)
                OnCommand(Page, LOWORD(wParam));
            return TRUE;

        case WM_NOTIFY:
        {
            LPNMLISTVIEW Notify = (LPNMLISTVIEW)lParam;

            if (Notify->hdr.idFrom != IDC_DEVICELIST)
                break;
            if (Notify->hdr.code == LVN_DELETEITEM)
                HeapFree(GetProcessHeap(), 0, (PVOID)Notify->lParam);
            else if (Notify->hdr.code == LVN_ITEMCHANGED)
                UpdateButtons(Page);
            else if (Notify->hdr.code == NM_DBLCLK)
                OnCommand(Page, IDC_PAIR);
            break;
        }

        case WM_SEARCH_DONE:
            Page->Busy = FALSE;
            FillDeviceList(Page);
            LoadStringW(hApplet, IDS_FOUND, szText, ARRAYSIZE(szText));
            SetDlgItemTextW(hwndDlg, IDC_STATUS, szText);
            UpdateButtons(Page);
            return TRUE;

        case WM_PAIR_DONE:
            Page->Busy = FALSE;
            FillDeviceList(Page);
            FormatText(szText, ARRAYSIZE(szText), wParam ? IDS_PAIR_FAILED : IDS_PAIR_OK,
                       Page->Pairing.Name, (ULONG)wParam);
            SetDlgItemTextW(hwndDlg, IDC_STATUS, szText);
            UpdateButtons(Page);
            return TRUE;

        case WM_DESTROY:
            SetWindowLongPtrW(hwndDlg, DWLP_USER, 0);
            ReleasePage(Page);
            break;
    }

    return FALSE;
}

static VOID
ShowBluetoothProperties(
    HWND hwndParent)
{
    PROPSHEETPAGEW psp;
    PROPSHEETHEADERW psh;
    HPROPSHEETPAGE hpsp;
    INITCOMMONCONTROLSEX InitControls;

    InitControls.dwSize = sizeof(InitControls);
    InitControls.dwICC = ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&InitControls);

    ZeroMemory(&psp, sizeof(psp));
    psp.dwSize = sizeof(psp);
    psp.dwFlags = PSP_DEFAULT;
    psp.hInstance = hApplet;
    psp.pszTemplate = MAKEINTRESOURCEW(IDD_DEVICES);
    psp.pfnDlgProc = DevicesPageProc;

    hpsp = CreatePropertySheetPageW(&psp);
    if (hpsp == NULL)
        return;

    ZeroMemory(&psh, sizeof(psh));
    psh.dwSize = sizeof(psh);
    psh.dwFlags = PSH_USEICONID;
    psh.hwndParent = hwndParent;
    psh.hInstance = hApplet;
    psh.pszIcon = MAKEINTRESOURCEW(IDI_CPLICON);
    psh.pszCaption = MAKEINTRESOURCEW(IDS_CPLNAME);
    psh.nPages = 1;
    psh.nStartPage = 0;
    psh.phpage = &hpsp;

    if (PropertySheetW(&psh) < 0)
        DestroyPropertySheetPage(hpsp);
}

/*********************************************************************
 * CPlApplet (bthprops.cpl.@)
 *
 * Control Panel entry point.
 */
LONG CALLBACK
CPlApplet(
    HWND hwndCpl,
    UINT uMsg,
    LPARAM lParam1,
    LPARAM lParam2)
{
    UNREFERENCED_PARAMETER(lParam1);

    switch (uMsg)
    {
        case CPL_INIT:
            return TRUE;

        case CPL_GETCOUNT:
            /* Without a radio there is nothing to configure, so hide the applet */
            return HasBluetoothRadio() ? 1 : 0;

        case CPL_INQUIRE:
        {
            CPLINFO *pCplInfo = (CPLINFO *)lParam2;

            pCplInfo->lData = 0;
            pCplInfo->idIcon = IDI_CPLICON;
            pCplInfo->idName = IDS_CPLNAME;
            pCplInfo->idInfo = IDS_CPLDESCRIPTION;
            return 0;
        }

        case CPL_DBLCLK:
            ShowBluetoothProperties(hwndCpl);
            break;

        case CPL_STOP:
        case CPL_EXIT:
            break;
    }

    return FALSE;
}

BOOL WINAPI
DllMain(
    HINSTANCE hinstDLL,
    DWORD dwReason,
    LPVOID lpvReserved)
{
    UNREFERENCED_PARAMETER(lpvReserved);

    switch (dwReason)
    {
        case DLL_PROCESS_ATTACH:
            hApplet = hinstDLL;
            DisableThreadLibraryCalls(hinstDLL);
            break;
    }

    return TRUE;
}
