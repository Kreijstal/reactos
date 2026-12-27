/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for WM_INPUT for the input of SendInput, mouse_event and keybd_event
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include "precomp.h"

#define EXTRA_INFO 0x1234567

static RAWINPUT s_Input[8];
static WPARAM s_Code[8];
static UINT s_cInput;

static LRESULT CALLBACK RawWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    UINT cb = sizeof(RAWINPUT);

    if (msg == WM_INPUT && s_cInput < _countof(s_Input))
    {
        s_Code[s_cInput] = GET_RAWINPUT_CODE_WPARAM(wParam);
        ok(GetRawInputData((HRAWINPUT)lParam, RID_INPUT, &s_Input[s_cInput], &cb,
                           sizeof(RAWINPUTHEADER)) != (UINT)-1, "GetRawInputData failed\n");
        s_cInput++;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void Pump(void)
{
    MSG msg;

    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);
}

static void Reset(void)
{
    Pump();
    ZeroMemory(s_Input, sizeof(s_Input));
    s_cInput = 0;
}

static void Register(USHORT Usage, DWORD dwFlags, HWND hwnd)
{
    RAWINPUTDEVICE rid = { 1, Usage, dwFlags, hwnd };

    ok_int(RegisterRawInputDevices(&rid, 1, sizeof(rid)), TRUE);
}

#define SendMouse(x, y, data, flags) SendMouse_(__LINE__, x, y, data, flags)
static void SendMouse_(int line, LONG x, LONG y, DWORD data, DWORD flags)
{
    INPUT input = { INPUT_MOUSE };

    Reset();
    input.mi.dx = x;
    input.mi.dy = y;
    input.mi.mouseData = data;
    input.mi.dwFlags = flags;
    input.mi.dwExtraInfo = EXTRA_INFO;
    ok_(__FILE__, line)(SendInput(1, &input, sizeof(input)) == 1, "SendInput failed\n");
    Pump();
}

#define ok_mouse(flags, buttons, data, x, y) ok_mouse_(__LINE__, flags, buttons, data, x, y)
static void ok_mouse_(int line, USHORT Flags, USHORT Buttons, USHORT Data, LONG x, LONG y)
{
    const RAWMOUSE *rm = &s_Input[0].data.mouse;

    ok_(__FILE__, line)(s_cInput == 1, "%u WM_INPUT\n", s_cInput);
    if (s_cInput == 0)
        return;
    ok_(__FILE__, line)(s_Code[0] == RIM_INPUT, "wParam %Iu\n", s_Code[0]);
    ok_(__FILE__, line)(s_Input[0].header.dwType == RIM_TYPEMOUSE, "Type %lu\n", s_Input[0].header.dwType);
    ok_(__FILE__, line)(s_Input[0].header.hDevice == NULL, "Device %p\n", s_Input[0].header.hDevice);
    ok_(__FILE__, line)(rm->usFlags == Flags, "Flags 0x%x\n", rm->usFlags);
    ok_(__FILE__, line)(rm->usButtonFlags == Buttons, "Buttons 0x%x\n", rm->usButtonFlags);
    ok_(__FILE__, line)(rm->usButtonData == Data, "Data 0x%x\n", rm->usButtonData);
    ok_(__FILE__, line)(rm->lLastX == x && rm->lLastY == y, "Move %ld,%ld\n", rm->lLastX, rm->lLastY);
    ok_(__FILE__, line)(rm->ulExtraInformation == EXTRA_INFO, "Extra 0x%lx\n", rm->ulExtraInformation);
}

static void Test_Mouse(HWND hwnd)
{
    Register(2, 0, hwnd);

    SendMouse(5, -3, 0, MOUSEEVENTF_MOVE);
    ok_mouse(MOUSE_MOVE_RELATIVE, 0, 0, 5, -3);
    SendMouse(0x8000, 0x8000, 0, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE);
    ok_mouse(MOUSE_MOVE_ABSOLUTE, 0, 0, 0x8000, 0x8000);

    /* The buttons go to our window, which is around the center of the screen */
    SendMouse(0, 0, 0, MOUSEEVENTF_LEFTDOWN);
    ok_mouse(0, RI_MOUSE_LEFT_BUTTON_DOWN, 0, 0, 0);
    SendMouse(0, 0, 0, MOUSEEVENTF_LEFTUP);
    ok_mouse(0, RI_MOUSE_LEFT_BUTTON_UP, 0, 0, 0);
    SendMouse(0, 0, 0, MOUSEEVENTF_MIDDLEDOWN);
    ok_mouse(0, RI_MOUSE_MIDDLE_BUTTON_DOWN, 0, 0, 0);
    SendMouse(0, 0, 0, MOUSEEVENTF_MIDDLEUP);
    ok_mouse(0, RI_MOUSE_MIDDLE_BUTTON_UP, 0, 0, 0);
    SendMouse(0, 0, XBUTTON1, MOUSEEVENTF_XDOWN);
    ok_mouse(0, RI_MOUSE_BUTTON_4_DOWN, 0, 0, 0);
    SendMouse(0, 0, XBUTTON1, MOUSEEVENTF_XUP);
    ok_mouse(0, RI_MOUSE_BUTTON_4_UP, 0, 0, 0);
    SendMouse(0, 0, XBUTTON2, MOUSEEVENTF_XDOWN);
    ok_mouse(0, RI_MOUSE_BUTTON_5_DOWN, 0, 0, 0);
    SendMouse(0, 0, XBUTTON2, MOUSEEVENTF_XUP);
    ok_mouse(0, RI_MOUSE_BUTTON_5_UP, 0, 0, 0);
    SendMouse(0, 0, (DWORD)-WHEEL_DELTA, MOUSEEVENTF_WHEEL);
    ok_mouse(0, RI_MOUSE_WHEEL, (USHORT)-WHEEL_DELTA, 0, 0);

    /* The old function gives the same */
    Reset();
    mouse_event(MOUSEEVENTF_MOVE, 2, 1, 0, EXTRA_INFO);
    Pump();
    ok_mouse(MOUSE_MOVE_RELATIVE, 0, 0, 2, 1);

    /* The keyboard isn't registered */
    Reset();
    keybd_event('A', 0x1e, 0, 0);
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, 0);
    Pump();
    ok_int(s_cInput, 0);

    Register(2, RIDEV_REMOVE, NULL);
    SendMouse(5, 0, 0, MOUSEEVENTF_MOVE);
    ok_int(s_cInput, 0);
}

#define ok_key(i, scan, vkey, flags, msg) ok_key_(__LINE__, i, scan, vkey, flags, msg)
static void ok_key_(int line, UINT i, USHORT Scan, USHORT Vk, USHORT Flags, UINT Message)
{
    const RAWKEYBOARD *kb = &s_Input[i].data.keyboard;

    ok_(__FILE__, line)(s_cInput > i, "%u WM_INPUT\n", s_cInput);
    if (s_cInput <= i)
        return;
    ok_(__FILE__, line)(s_Code[i] == RIM_INPUT, "wParam %Iu\n", s_Code[i]);
    ok_(__FILE__, line)(s_Input[i].header.dwType == RIM_TYPEKEYBOARD, "Type %lu\n", s_Input[i].header.dwType);
    ok_(__FILE__, line)(s_Input[i].header.hDevice == NULL, "Device %p\n", s_Input[i].header.hDevice);
    ok_(__FILE__, line)(kb->MakeCode == Scan, "Scan code 0x%x\n", kb->MakeCode);
    ok_(__FILE__, line)(kb->VKey == Vk, "Key 0x%x\n", kb->VKey);
    ok_(__FILE__, line)(kb->Flags == Flags, "Flags 0x%x\n", kb->Flags);
    ok_(__FILE__, line)(kb->Message == Message, "Message 0x%x\n", kb->Message);
    ok_(__FILE__, line)(kb->ExtraInformation == EXTRA_INFO, "Extra 0x%lx\n", kb->ExtraInformation);
}

static void Test_Keyboard(HWND hwnd)
{
    INPUT input[2] = { { INPUT_KEYBOARD }, { INPUT_KEYBOARD } };

    Register(6, 0, hwnd);

    Reset();
    keybd_event('A', 0x1e, 0, EXTRA_INFO);
    keybd_event('A', 0x1e, KEYEVENTF_KEYUP, EXTRA_INFO);
    keybd_event(VK_DOWN, 0x50, KEYEVENTF_EXTENDEDKEY, EXTRA_INFO);
    keybd_event(VK_DOWN, 0x50, KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP, EXTRA_INFO);
    keybd_event(VK_LSHIFT, 0x2a, 0, EXTRA_INFO);
    keybd_event(VK_LSHIFT, 0x2a, KEYEVENTF_KEYUP, EXTRA_INFO);
    Pump();
    ok_int(s_cInput, 6);
    ok_key(0, 0x1e, 'A', RI_KEY_MAKE, WM_KEYDOWN);
    ok_key(1, 0x1e, 'A', RI_KEY_BREAK, WM_KEYUP);
    ok_key(2, 0x50, VK_DOWN, RI_KEY_E0, WM_KEYDOWN);
    ok_key(3, 0x50, VK_DOWN, RI_KEY_E0 | RI_KEY_BREAK, WM_KEYUP);
    ok_key(4, 0x2a, VK_SHIFT, RI_KEY_MAKE, WM_KEYDOWN);
    ok_key(5, 0x2a, VK_SHIFT, RI_KEY_BREAK, WM_KEYUP);

    /* A character isn't a key */
    Reset();
    input[0].ki.wScan = input[1].ki.wScan = 0x3c0;
    input[0].ki.dwFlags = KEYEVENTF_UNICODE;
    input[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    ok_int(SendInput(2, input, sizeof(INPUT)), 2);
    Pump();
    ok_int(s_cInput, 0);

    /* Much more input than anyone reads */
    Reset();
    Register(6, RIDEV_REMOVE, NULL);
    Register(2, 0, hwnd);
    {
        UINT i;
        for (i = 0; i < 20000; ++i)
            mouse_event(MOUSEEVENTF_MOVE, (i & 1) ? 1 : -1, 0, 0, 0);
    }
    Register(2, RIDEV_REMOVE, NULL);
    Pump();
    ok_int(s_cInput, _countof(s_Input));
}

static void Test_Sink(HWND hwnd)
{
    HWND hwndOther;
    DWORD dwThread = GetCurrentThreadId();

    /* The desktop window belongs to another thread, so our queue isn't the one with the focus */
    hwndOther = GetShellWindow();
    if (!hwndOther || GetWindowThreadProcessId(hwndOther, NULL) == dwThread || !SetForegroundWindow(hwndOther))
    {
        skip("There is no other window\n");
        return;
    }
    Sleep(200);
    Register(2, 0, hwnd);
    SendMouse(5, 0, 0, MOUSEEVENTF_MOVE);
    ok_int(s_cInput, 0);
    Register(2, RIDEV_INPUTSINK, hwnd);
    SendMouse(5, 0, 0, MOUSEEVENTF_MOVE);
    ok_int(s_cInput, 1);
    ok(s_Code[0] == RIM_INPUTSINK, "wParam %Iu\n", s_Code[0]);
    Register(2, RIDEV_REMOVE, NULL);
}

/* Another process registers the same device */
static void RawInputChild(void)
{
    RAWINPUTDEVICE rid;
    UINT cDevices = 0;
    HANDLE hReady, hSent;
    HWND hwnd;

    hReady = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"RawInputReady");
    hSent = OpenEventW(SYNCHRONIZE, FALSE, L"RawInputSent");
    ok(hReady && hSent, "OpenEvent failed: %lu\n", GetLastError());

    ok_int(GetRegisteredRawInputDevices(NULL, &cDevices, sizeof(rid)), 0);
    ok_int(cDevices, 0);

    hwnd = CreateWindowExW(0, L"static", L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)RawWindowProc);
    Register(2, RIDEV_INPUTSINK, hwnd);
    Reset();
    SetEvent(hReady);

    ok(WaitForSingleObject(hSent, 10000) == WAIT_OBJECT_0, "No input was sent\n");
    Pump();
    ok_int(s_cInput, 1);
    ok(s_Code[0] == RIM_INPUTSINK, "wParam %Iu\n", s_Code[0]);
    /* It ends without RIDEV_REMOVE */
}

static void Test_TwoProcesses(HWND hwnd)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 20];
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    RAWINPUTDEVICE rid[2];
    UINT cDevices = _countof(rid);
    HANDLE hReady, hSent;

    hReady = CreateEventW(NULL, FALSE, FALSE, L"RawInputReady");
    hSent = CreateEventW(NULL, FALSE, FALSE, L"RawInputSent");
    Register(2, 0, hwnd);

    GetModuleFileNameW(NULL, Path, _countof(Path));
    _snwprintf(CommandLine, _countof(CommandLine), L"\"%s\" RawInput child", Path);
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Info))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        return;
    }
    ok(WaitForSingleObject(hReady, 10000) == WAIT_OBJECT_0, "The child is not ready\n");

    /* Both processes get it */
    SendMouse(5, 0, 0, MOUSEEVENTF_MOVE);
    ok_int(s_cInput, 1);
    ok(s_Code[0] == RIM_INPUT, "wParam %Iu\n", s_Code[0]);
    SetEvent(hSent);
    winetest_wait_child_process(Info.hProcess);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);

    /* The end of the child does not change our registration */
    ok_int(GetRegisteredRawInputDevices(rid, &cDevices, sizeof(rid[0])), 1);
    ok(rid[0].hwndTarget == hwnd, "The window is %p, expected %p\n", rid[0].hwndTarget, hwnd);
    SendMouse(-5, 0, 0, MOUSEEVENTF_MOVE);
    ok_int(s_cInput, 1);

    Register(2, RIDEV_REMOVE, NULL);
    CloseHandle(hReady);
    CloseHandle(hSent);
}

START_TEST(RawInput)
{
    HWND hwnd;
    POINT pt;

    if (wcsstr(GetCommandLineW(), L" child"))
    {
        RawInputChild();
        return;
    }

    GetCursorPos(&pt);
    hwnd = CreateWindowExW(WS_EX_TOPMOST, L"static", L"", WS_POPUP | WS_VISIBLE, 0, 0,
                           GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), NULL, NULL, NULL, NULL);
    ok(hwnd != NULL, "No window\n");
    if (!hwnd)
        return;
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)RawWindowProc);
    SetForegroundWindow(hwnd);
    Pump();
    ok(GetForegroundWindow() == hwnd, "The window isn't the foreground window\n");

    Test_Mouse(hwnd);
    Test_Keyboard(hwnd);
    Test_TwoProcesses(hwnd);
    Test_Sink(hwnd);

    DestroyWindow(hwnd);
    SetCursorPos(pt.x, pt.y);
}
