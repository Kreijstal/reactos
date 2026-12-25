/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     LGPL-2.0-or-later (https://spdx.org/licenses/LGPL-2.0-or-later)
 * PURPOSE:     Test the deletion of a fiber with active activation contexts
 * COPYRIGHT:   Copyright 2026 Kreijstal (rainb@tfwno.gf)
 */

#include "precomp.h"

typedef PVOID (FASTCALL *ACTIVATE_FAST)(PRTL_CALLER_ALLOCATED_ACTIVATION_CONTEXT_STACK_FRAME_EXTENDED, PVOID);

static ACTIVATE_FAST pActivateFast;
static PVOID MainFiber;
static HANDLE Context;

static const char Manifest[] =
    "<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">"
    "<assemblyIdentity version=\"1.0.0.0\" name=\"FiberActCtx\" type=\"win32\"/>"
    "</assembly>";

static HANDLE CreateContext(void)
{
    WCHAR Path[MAX_PATH], File[MAX_PATH];
    ACTCTXW ActCtx = { sizeof(ActCtx) };
    HANDLE Handle;
    DWORD Written;

    GetTempPathW(_countof(Path), Path);
    GetTempFileNameW(Path, L"act", 0, File);
    Handle = CreateFileW(File, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (Handle == INVALID_HANDLE_VALUE)
        return Handle;
    WriteFile(Handle, Manifest, sizeof(Manifest) - 1, &Written, NULL);
    CloseHandle(Handle);

    ActCtx.lpSource = File;
    Handle = CreateActCtxW(&ActCtx);
    DeleteFileW(File);
    return Handle;
}

static BOOL IsContextAlive(void)
{
    ACTIVATION_CONTEXT_BASIC_INFORMATION Info = { NULL };

    return QueryActCtxW(QUERY_ACTCTX_FLAG_NO_ADDREF, Context, NULL, ActivationContextBasicInformation,
                        &Info, sizeof(Info), NULL) &&
           Info.hActCtx == Context;
}

/* The loader has such a frame on the stack while it calls a DLL */
static VOID WINAPI FastFiber(LPVOID Parameter)
{
    RTL_CALLER_ALLOCATED_ACTIVATION_CONTEXT_STACK_FRAME_EXTENDED Frame = { sizeof(Frame) };

    Frame.Format = RTL_CALLER_ALLOCATED_ACTIVATION_CONTEXT_STACK_FRAME_FORMAT_WHISTLER;
    pActivateFast(&Frame, Context);
    SwitchToFiber(MainFiber);
}

static VOID WINAPI HeapFiber(LPVOID Parameter)
{
    ULONG_PTR Cookie;

    ActivateActCtx(Context, &Cookie);
    SwitchToFiber(MainFiber);
}

static void TestDelete(const char *Name, LPFIBER_START_ROUTINE Routine)
{
    NTSTATUS Status = STATUS_SUCCESS;
    PVOID Fiber;

    Fiber = CreateFiber(0, Routine, NULL);
    ok(Fiber != NULL, "%s: CreateFiber failed, error %lu\n", Name, GetLastError());
    if (!Fiber)
        return;
    SwitchToFiber(Fiber);

    SetLastError(0xdeadbeef);
    _SEH2_TRY
    {
        DeleteFiber(Fiber);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    ok(Status == STATUS_SUCCESS, "%s: DeleteFiber raised 0x%lx\n", Name, Status);
    ok(GetLastError() == 0xdeadbeef, "%s: DeleteFiber set the error %lu\n", Name, GetLastError());
    ok(IsContextAlive(), "%s: the activation context is gone\n", Name);
}

START_TEST(FiberActCtx)
{
    int i;

    pActivateFast = (PVOID)GetProcAddress(GetModuleHandleW(L"ntdll"),
                                          "RtlActivateActivationContextUnsafeFast");
    Context = CreateContext();
    ok(Context != INVALID_HANDLE_VALUE, "CreateActCtxW failed, error %lu\n", GetLastError());
    if (Context == INVALID_HANDLE_VALUE)
        return;
    MainFiber = ConvertThreadToFiber(NULL);
    ok(MainFiber != NULL, "ConvertThreadToFiber failed, error %lu\n", GetLastError());

    if (MainFiber)
    {
        for (i = 0; i < 3; i++)
            TestDelete("Frame in the heap", HeapFiber);
        if (pActivateFast)
        {
            for (i = 0; i < 3; i++)
                TestDelete("Frame on the stack", FastFiber);
        }
        else
        {
            skip("No RtlActivateActivationContextUnsafeFast\n");
        }
        ConvertFiberToThread();
    }
    ReleaseActCtx(Context);
}
