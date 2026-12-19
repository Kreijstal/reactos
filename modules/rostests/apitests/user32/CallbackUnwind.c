/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test that a window procedure called back from the kernel can unwind to the caller of the system call
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include "precomp.h"

#ifdef _M_AMD64

typedef enum _WALK_RESULT
{
    WalkNotRun,
    WalkReachedCaller,
    WalkNoUnwindInfo,
    WalkBadFramePointer,
    WalkBadStackPointer,
    WalkTooDeep
} WALK_RESULT;

static const char *WalkResultText[] =
{
    "not run", "reached the caller", "frame without unwind info",
    "frame pointer outside the stack", "stack pointer outside the stack", "too many frames"
};

static DWORD64 TargetBegin;
static WALK_RESULT WalkResult;
static ULONG WalkFrames;
static DWORD64 WalkFailRip, WalkFailValue;
static BOOL InDispatch;

/* Walk the stack of the current thread like a sampling profiler does,
   without touching memory that is not on the stack */
static DECLSPEC_NOINLINE WALK_RESULT WalkToTarget(void)
{
    NT_TIB *Tib = (NT_TIB *)NtCurrentTeb();
    DWORD64 Low = (DWORD64)Tib->StackLimit, High = (DWORD64)Tib->StackBase;
    CONTEXT Context;
    ULONG Frame;

    RtlCaptureContext(&Context);

    for (Frame = 0; Frame < 256; Frame++)
    {
        DWORD64 ImageBase, PreviousRsp = Context.Rsp, EstablisherFrame;
        PRUNTIME_FUNCTION Function;
        PVOID HandlerData;
        PBYTE UnwindInfo;
        ULONG FrameRegister;

        WalkFrames = Frame;
        Function = RtlLookupFunctionEntry(Context.Rip, &ImageBase, NULL);
        if (!Function)
        {
            WalkFailRip = Context.Rip;
            WalkFailValue = Context.Rsp;
            return WalkNoUnwindInfo;
        }

        if (ImageBase + Function->BeginAddress == TargetBegin)
            return WalkReachedCaller;

        /* A function with a frame register is unwound through it */
        UnwindInfo = (PBYTE)(ImageBase + Function->UnwindData);
        FrameRegister = UnwindInfo[3] & 0xF;
        if (FrameRegister != 0)
        {
            DWORD64 Value = (&Context.Rax)[FrameRegister];
            if (Value < Low || Value >= High)
            {
                WalkFailRip = Context.Rip;
                WalkFailValue = Value;
                return WalkBadFramePointer;
            }
        }

        RtlVirtualUnwind(UNW_FLAG_NHANDLER, ImageBase, Context.Rip, Function,
                         &Context, &HandlerData, &EstablisherFrame, NULL);

        if (Context.Rsp <= PreviousRsp || Context.Rsp >= High)
        {
            WalkFailRip = Context.Rip;
            WalkFailValue = Context.Rsp;
            return WalkBadStackPointer;
        }
    }

    return WalkTooDeep;
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT Message, WPARAM wParam, LPARAM lParam)
{
    if (Message == WM_CREATE && TargetBegin != 0)
    {
        WalkResult = WalkToTarget();
    }
    else if (Message == WM_PAINT)
    {
        PAINTSTRUCT ps;

        BeginPaint(hWnd, &ps);
        EndPaint(hWnd, &ps);
        if (InDispatch)
            WalkResult = WalkToTarget();
        return 0;
    }

    return DefWindowProcW(hWnd, Message, wParam, lParam);
}

/* Both of these make the system call whose callback runs the window procedure */
static DECLSPEC_NOINLINE HWND CreateTheWindow(void)
{
    return CreateWindowExW(0, L"CallbackUnwind", L"CallbackUnwind",
                           WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                           0, 0, 200, 200, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static DECLSPEC_NOINLINE BOOL DispatchThePaint(HWND hWnd)
{
    BOOL Dispatched = FALSE;
    MSG Msg;

    InvalidateRect(hWnd, NULL, TRUE);
    InDispatch = TRUE;
    while (PeekMessageW(&Msg, hWnd, WM_PAINT, WM_PAINT, PM_REMOVE))
    {
        DispatchMessageW(&Msg);
        Dispatched = TRUE;
    }
    InDispatch = FALSE;
    return Dispatched;
}

static DWORD64 FunctionBegin(PVOID Address)
{
    DWORD64 ImageBase;
    PRUNTIME_FUNCTION Function = RtlLookupFunctionEntry((DWORD64)Address, &ImageBase, NULL);

    return Function ? ImageBase + Function->BeginAddress : 0;
}

START_TEST(CallbackUnwind)
{
    WNDCLASSW Class = { 0 };
    HWND hWnd;

    Class.lpfnWndProc = WndProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    Class.lpszClassName = L"CallbackUnwind";
    ok(RegisterClassW(&Class) != 0, "RegisterClassW failed with %lu\n", GetLastError());

    /* WM_CREATE is sent from inside NtUserCreateWindowEx */
    TargetBegin = FunctionBegin((PVOID)CreateTheWindow);
    ok(TargetBegin != 0, "CreateTheWindow has no unwind info\n");
    WalkResult = WalkNotRun;
    hWnd = CreateTheWindow();
    ok(hWnd != NULL, "CreateWindowExW failed with %lu\n", GetLastError());
    ok(WalkResult == WalkReachedCaller,
       "WM_CREATE: walk stopped after %lu frames: %s at %p (value %p)\n",
       WalkFrames, WalkResultText[WalkResult], (PVOID)WalkFailRip, (PVOID)WalkFailValue);

    /* WM_PAINT of a window procedure on the client side is dispatched through NtUserDispatchMessage */
    TargetBegin = FunctionBegin((PVOID)DispatchThePaint);
    ok(TargetBegin != 0, "DispatchThePaint has no unwind info\n");
    WalkResult = WalkNotRun;
    ok(DispatchThePaint(hWnd), "no WM_PAINT was dispatched\n");
    ok(WalkResult == WalkReachedCaller,
       "WM_PAINT: walk stopped after %lu frames: %s at %p (value %p)\n",
       WalkFrames, WalkResultText[WalkResult], (PVOID)WalkFailRip, (PVOID)WalkFailValue);

    DestroyWindow(hWnd);
    UnregisterClassW(L"CallbackUnwind", GetModuleHandleW(NULL));
}

#else

START_TEST(CallbackUnwind)
{
    skip("The test is for the amd64 unwinder\n");
}

#endif
