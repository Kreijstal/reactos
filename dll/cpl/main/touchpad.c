/*
 * PROJECT: ReactOS Mouse Control Panel
 * LICENSE: GPL-2.0-or-later
 * PURPOSE: Scrolling for PS/2 touchpads
 */

#include "main.h"
#include <setupapi.h>
#include <winioctl.h>
#include <initguid.h>
#include <ntddmou.h>
#include <reactos/drivers/touchpad.h>
#include <strsafe.h>

static BOOL
QueryTouchpad(HANDLE Device, PTOUCHPAD_INFO Info)
{
    DWORD Bytes;

    return DeviceIoControl(Device, IOCTL_MOUSE_QUERY_TOUCHPAD, NULL, 0,
                           Info, sizeof(*Info), &Bytes, NULL) && Bytes == sizeof(*Info);
}

static HANDLE
OpenTouchpad(VOID)
{
    HDEVINFO Devices;
    SP_DEVICE_INTERFACE_DATA Interface = {sizeof(Interface)};
    SP_DEVINFO_DATA Data = {sizeof(Data)};
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W Detail;
    HANDLE Device = INVALID_HANDLE_VALUE;
    TOUCHPAD_INFO Info;
    WCHAR Service[32];
    DWORD Index, Size;

    Devices = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_MOUSE, NULL, NULL,
                                   DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (Devices == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;

    for (Index = 0; SetupDiEnumDeviceInterfaces(Devices, NULL, &GUID_DEVINTERFACE_MOUSE,
                                                Index, &Interface); ++Index)
    {
        Size = 0;
        SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, NULL, 0, &Size, NULL);
        if (Size < sizeof(*Detail))
            continue;

        Detail = HeapAlloc(GetProcessHeap(), 0, Size);
        if (!Detail)
            break;

        Detail->cbSize = sizeof(*Detail);
        if (SetupDiGetDeviceInterfaceDetailW(Devices, &Interface, Detail, Size, NULL, &Data) &&
            SetupDiGetDeviceRegistryPropertyW(Devices, &Data, SPDRP_SERVICE, NULL,
                                              (PBYTE)Service, sizeof(Service), NULL) &&
            !lstrcmpiW(Service, L"i8042prt"))
        {
            Device = CreateFileW(Detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
        }
        HeapFree(GetProcessHeap(), 0, Detail);
        if (Device != INVALID_HANDLE_VALUE)
        {
            if (QueryTouchpad(Device, &Info))
                break;
            CloseHandle(Device);
            Device = INVALID_HANDLE_VALUE;
        }
    }

    SetupDiDestroyDeviceInfoList(Devices);
    return Device;
}

static BOOL
ApplyTouchpad(HANDLE Device, DWORD Options)
{
    const WCHAR KeyName[] = L"SYSTEM\\CurrentControlSet\\Services\\" TOUCHPAD_PARAMETERS;
    HKEY Key;
    LONG Result;
    DWORD Bytes;
    TOUCHPAD_INFO Info;

    if (!QueryTouchpad(Device, &Info))
        return FALSE;
    if (Info.Options == Options || !Info.HardwareVersion)
        return TRUE;

    Result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, NULL, 0,
                             KEY_SET_VALUE, NULL, &Key, NULL);
    if (Result != ERROR_SUCCESS)
        return FALSE;

    Result = RegSetValueExW(Key, TOUCHPAD_SCROLL_VALUE, 0, REG_DWORD,
                            (const BYTE *)&Options, sizeof(Options));
    RegCloseKey(Key);
    return Result == ERROR_SUCCESS &&
           DeviceIoControl(Device, IOCTL_MOUSE_RELOAD_TOUCHPAD, NULL, 0, NULL, 0, &Bytes, NULL) &&
           QueryTouchpad(Device, &Info) && Info.Options == Options;
}

static VOID
UpdateStatus(HWND Dialog, const TOUCHPAD_INFO *Info)
{
    WCHAR Format[160], Text[200];

    if (Info->HardwareVersion)
    {
        LoadStringW(hApplet, IDS_PAD_STATUS, Format, ARRAYSIZE(Format));
        StringCchPrintfW(Text, ARRAYSIZE(Text), Format,
                         Info->HardwareVersion, Info->FirmwareVersion,
                         Info->TwoFingerReports, Info->WheelReports);
    }
    else
        LoadStringW(hApplet, IDS_PAD_FALLBACK, Text, ARRAYSIZE(Text));
    SetDlgItemTextW(Dialog, IDC_PAD_STATUS, Text);
}

static INT_PTR CALLBACK
TouchpadProc(HWND Dialog, UINT Message, WPARAM wParam, LPARAM lParam)
{
    static const struct { INT Id; DWORD Bit; } Checks[] =
    {
        { IDC_PAD_TWO_FINGER, TOUCHPAD_TWO_FINGER },
        { IDC_PAD_EDGE, TOUCHPAD_RIGHT_EDGE },
        { IDC_PAD_NATURAL, TOUCHPAD_NATURAL },
        { IDC_PAD_INERTIA, TOUCHPAD_INERTIA },
    };
    HANDLE Device = (HANDLE)GetWindowLongPtrW(Dialog, DWLP_USER);
    TOUCHPAD_INFO Info;
    DWORD Options;
    UINT i;
    WCHAR Error[160];

    switch (Message)
    {
        case WM_INITDIALOG:
            Device = (HANDLE)((LPPROPSHEETPAGEW)lParam)->lParam;
            SetWindowLongPtrW(Dialog, DWLP_USER, (LONG_PTR)Device);
            if (!QueryTouchpad(Device, &Info))
                return FALSE;
            for (i = 0; i < ARRAYSIZE(Checks); ++i)
            {
                CheckDlgButton(Dialog, Checks[i].Id, (Info.Options & Checks[i].Bit) ? BST_CHECKED : BST_UNCHECKED);
                EnableWindow(GetDlgItem(Dialog, Checks[i].Id), Info.HardwareVersion &&
                             (Checks[i].Bit != TOUCHPAD_RIGHT_EDGE || Info.EdgeStart));
            }
            SendDlgItemMessageW(Dialog, IDC_PAD_SPEED, TBM_SETRANGE, TRUE,
                                MAKELPARAM(TOUCHPAD_SPEED_MIN, TOUCHPAD_SPEED_MAX));
            SendDlgItemMessageW(Dialog, IDC_PAD_SPEED, TBM_SETPOS, TRUE, Info.Options >> TOUCHPAD_SPEED_SHIFT);
            EnableWindow(GetDlgItem(Dialog, IDC_PAD_SPEED), Info.HardwareVersion != 0);
            UpdateStatus(Dialog, &Info);
            return TRUE;

        case WM_COMMAND:
            if (HIWORD(wParam) != BN_CLICKED)
                return FALSE;
            /* Fall through */
        case WM_HSCROLL:
            PropSheet_Changed(GetParent(Dialog), Dialog);
            return TRUE;

        case WM_TIMER:
            if (wParam == 1 && QueryTouchpad(Device, &Info))
                UpdateStatus(Dialog, &Info);
            break;

        case WM_NOTIFY:
            switch (((LPNMHDR)lParam)->code)
            {
                case PSN_SETACTIVE:
                    SetTimer(Dialog, 1, 500, NULL);
                    break;
                case PSN_KILLACTIVE:
                    KillTimer(Dialog, 1);
                    break;
                case PSN_APPLY:
                    Options = (DWORD)SendDlgItemMessageW(Dialog, IDC_PAD_SPEED, TBM_GETPOS, 0, 0)
                              << TOUCHPAD_SPEED_SHIFT;
                    for (i = 0; i < ARRAYSIZE(Checks); ++i)
                        if (IsDlgButtonChecked(Dialog, Checks[i].Id) == BST_CHECKED)
                            Options |= Checks[i].Bit;
                    if (!ApplyTouchpad(Device, Options))
                    {
                        LoadStringW(hApplet, IDS_PAD_SAVE_ERROR, Error, ARRAYSIZE(Error));
                        MessageBoxW(Dialog, Error, NULL, MB_OK | MB_ICONERROR);
                        SetWindowLongPtrW(Dialog, DWLP_MSGRESULT, PSNRET_INVALID);
                        return TRUE;
                    }
                    break;
            }
            break;
    }
    return FALSE;
}

HANDLE
AddTouchpadPage(PROPSHEETHEADER *Header)
{
    PROPSHEETPAGEW Page = {0};
    HPROPSHEETPAGE Handle;
    HANDLE Device = OpenTouchpad();

    if (Device == INVALID_HANDLE_VALUE)
        return Device;

    Page.dwSize = sizeof(Page);
    Page.hInstance = hApplet;
    Page.pszTemplate = MAKEINTRESOURCEW(IDD_PAGE_TOUCHPAD);
    Page.pfnDlgProc = TouchpadProc;
    Page.lParam = (LPARAM)Device;
    Handle = CreatePropertySheetPageW(&Page);
    if (Handle && PropSheetAddPage(Handle, (LPARAM)Header))
        return Device;

    if (Handle)
        DestroyPropertySheetPage(Handle);
    CloseHandle(Device);
    return INVALID_HANDLE_VALUE;
}
