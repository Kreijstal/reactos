/*
 * PROJECT:         ReactOS api tests
 * LICENSE:         GPL - See COPYING in the top level directory
 * PURPOSE:         Test for GetKeyState
 * PROGRAMMERS:     Giannis Adamopoulos
 */

#include "precomp.h"

static HHOOK hKbdHook, hKbdLLHook;

LRESULT CALLBACK KeyboardProc(int code, WPARAM wParam,  LPARAM lParam)
{
    BOOL pressed = !(lParam & (1<<31));
	BOOL altPressed = lParam & (1<<29);

    if(pressed)
	{
	    ok(altPressed,"\n");
	    ok((GetKeyState(VK_MENU) & 0x8000), "Alt should not be pressed\n");\
		ok((GetKeyState(VK_LMENU) & 0x8000), "Left alt should not be pressed\n");\
	}
	else
	{
	    ok(!altPressed,"\n");
	    ok(!(GetKeyState(VK_MENU) & 0x8000), "Alt should be pressed\n");
	    ok(!(GetKeyState(VK_LMENU) & 0x8000), "Left alt should be pressed\n");
	}

    return CallNextHookEx(hKbdHook, code, wParam, lParam);
}

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    PKBDLLHOOKSTRUCT pLLHook = (PKBDLLHOOKSTRUCT)lParam;

    if(wParam == WM_SYSKEYDOWN)
	{
	    ok(pLLHook->flags & LLKHF_ALTDOWN,"Didn't get LLKHF_ALTDOWN flag\n");
		ok((GetAsyncKeyState (VK_MENU) & 0x8000), "Alt should not be pressed in global kbd status\n");
	    ok(!(GetKeyState(VK_MENU) & 0x8000), "Alt should not be pressed in queue state\n");
		ok(!(GetAsyncKeyState (VK_LMENU) & 0x8000), "Left alt should not be pressed in global kbd status\n");
	    ok(!(GetKeyState(VK_LMENU) & 0x8000), "Left alt should not be pressed in queue state\n");
	}
	else if(wParam == WM_SYSKEYUP)
	{
	    ok(!(pLLHook->flags & LLKHF_ALTDOWN),"got LLKHF_ALTDOWN flag\n");
		ok(!(GetAsyncKeyState (VK_MENU) & 0x8000), "Alt should not be pressed in global kbd status\n");
	    ok((GetKeyState(VK_MENU) & 0x8000), "Alt should be pressed in queue state\n");
		ok(!(GetAsyncKeyState (VK_LMENU) & 0x8000), "Left alt should not be pressed in global kbd status\n");
	    ok((GetKeyState(VK_LMENU) & 0x8000), "Left alt should be pressed in queue state\n");
	}

	return CallNextHookEx(hKbdLLHook, nCode, wParam, lParam);
}

static LRESULT CALLBACK WndProc( HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam )
{
    if(msg == WM_SYSKEYDOWN)
	{
	    ok(wParam == VK_MENU, "Got wrong wParam in WM_SYSKEYDOWN (%d instead of %d)\n", wParam, VK_MENU );
	}
    return DefWindowProcA( hWnd, msg, wParam, lParam );
}

static HWND CreateTestWindow()
{
    MSG msg;
    WNDCLASSA  wclass;
    HANDLE hInstance = GetModuleHandleA( NULL );
    HWND hWndTest;

    wclass.lpszClassName = "InputSysKeyTestClass";
    wclass.style         = CS_HREDRAW | CS_VREDRAW;
    wclass.lpfnWndProc   = WndProc;
    wclass.hInstance     = hInstance;
    wclass.hIcon         = LoadIconA( 0, IDI_APPLICATION );
    wclass.hCursor       = LoadCursorA( NULL, IDC_ARROW );
    wclass.hbrBackground = (HBRUSH)( COLOR_WINDOW + 1 );
    wclass.lpszMenuName = 0;
    wclass.cbClsExtra    = 0;
    wclass.cbWndExtra    = 0;
    RegisterClassA( &wclass );
    /* create the test window that will receive the keystrokes */
    hWndTest = CreateWindowA( wclass.lpszClassName, "InputSysKeyTest",
                              WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, 0, 100, 100,
                              NULL, NULL, hInstance, NULL);
    assert( hWndTest );
    ShowWindow( hWndTest, SW_SHOW);
    SetWindowPos( hWndTest, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE|SWP_NOMOVE );
    SetForegroundWindow( hWndTest );
    UpdateWindow( hWndTest);

    /* flush pending messages */
    while (PeekMessage( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );

	return hWndTest;
}

static void Test_FilteredPeek(HWND hwnd)
{
    INPUT input[4] = {0};
    MSG msg;
    UINT i;

    if (GetFocus() != hwnd || (GetAsyncKeyState(VK_CONTROL) & 0x8000))
    {
        skip("Need keyboard focus and a released Ctrl key\n");
        return;
    }

    /* A busy application can have the entire shortcut queued before it
     * translates the first key. Character peeks must not process Ctrl-up. */
    for (i = 0; i < ARRAYSIZE(input); i++)
    {
        input[i].type = INPUT_KEYBOARD;
        input[i].ki.wVk = (i == 0 || i == 3) ? VK_LCONTROL : 'V';
        input[i].ki.dwFlags = (i >= 2) ? KEYEVENTF_KEYUP : 0;
    }
    ok(SendInput(ARRAYSIZE(input), input, sizeof(INPUT)) == ARRAYSIZE(input),
       "SendInput failed, error %lu\n", GetLastError());
    ok(PeekMessageW(&msg, hwnd, WM_KEYDOWN, WM_KEYDOWN, PM_NOREMOVE) &&
       msg.wParam == VK_CONTROL, "Expected Ctrl down\n");
    ok(!(GetKeyState(VK_CONTROL) & 0x8000), "Peek consumed Ctrl down\n");
    ok(PeekMessageW(&msg, hwnd, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) &&
       msg.wParam == VK_CONTROL, "Expected Ctrl down\n");
    ok(GetKeyState(VK_CONTROL) & 0x8000, "Ctrl should be down\n");
    ok(!PeekMessageW(&msg, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE), "Unexpected character\n");
    ok(GetKeyState(VK_CONTROL) & 0x8000, "Filtered peek released Ctrl\n");
    if (PeekMessageW(&msg, hwnd, WM_KEYDOWN, WM_KEYDOWN, PM_REMOVE) && msg.wParam == 'V')
    {
        BOOL gotChar;

        ok(GetKeyState(VK_CONTROL) & 0x8000, "Ctrl lost at V down\n");
        TranslateMessage(&msg);
        gotChar = PeekMessageW(&msg, hwnd, WM_CHAR, WM_CHAR, PM_REMOVE);
        ok(gotChar && msg.wParam == 0x16,
           "Expected Ctrl+V, got %#Ix\n", msg.wParam);
    }
    else
        ok(FALSE, "Expected V down\n");

    while (PeekMessageW(&msg, hwnd, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE))
        ;
    ok(!(GetKeyState(VK_CONTROL) & 0x8000), "Ctrl stuck after release\n");
}

void Test_GetKeyState()
{
	HWND hwnd;
    MSG msg;

	hwnd = CreateTestWindow();
    Test_FilteredPeek(hwnd);

	hKbdHook = SetWindowsHookEx(WH_KEYBOARD, KeyboardProc, GetModuleHandleA( NULL ), 0);
	hKbdLLHook = SetWindowsHookEx(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleA( NULL ), 0);

	ok(hKbdHook != NULL, "\n");
	ok(hKbdLLHook != NULL, "\n");

	keybd_event(VK_LMENU, 0, 0,0);

	while (PeekMessage( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );

	keybd_event(VK_LMENU, 0, KEYEVENTF_KEYUP,0);

	//fixme this hangs the test
    //while (PeekMessage( &msg, 0, 0, 0, PM_REMOVE|PM_NOYIELD )) DispatchMessageA( &msg );

	DestroyWindow(hwnd);

    while (PeekMessage( &msg, 0, 0, 0, PM_REMOVE )) DispatchMessageA( &msg );

	UnhookWindowsHookEx (hKbdHook);
	UnhookWindowsHookEx (hKbdLLHook);
}

START_TEST(GetKeyState)
{
    Test_GetKeyState();
}
