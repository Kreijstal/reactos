/*
 * Wine WOW64 ReactOS port 
 *
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         wow64win.dll
 * FILE:            dll/wow64win/user_ros.c
 * PROGRAMMER:      Marcin Jabłoński
 */

#include "wow64win_private.h"
#include <ntgdibad.h>

#include <intrin.h>
#pragma intrinsic(_ReturnAddress)

#include "../../../win32ss/include/callback.h"

#define DEFINE_USER32_CALLBACK(id, value, fn) NTSTATUS WINAPI wow64win_Nt ## fn (PVOID, ULONG);
#include "../../../win32ss/include/u32cb.h"  
#undef DEFINE_USER32_CALLBACK 

NTSTATUS WINAPI (*UserCallbacks[])(PVOID Arguments, ULONG ArgumentLength) = 
{
#define DEFINE_USER32_CALLBACK(id, value, fn) wow64win_Nt ## fn,
#include "../../../win32ss/include/u32cb.h"  
#undef DEFINE_USER32_CALLBACK 
};

static ULONG     hUser32 = 0;
static PFNCLIENT apfnClientProcs32W;
static PFNCLIENT apfnClientProcs32A;

static MSG32 *msg_64to32( const MSG *msg64, MSG32 *msg32 )
{
    MSG32 msg;

    if (!msg32) return NULL;

    msg.hwnd    = HandleToLong( msg64->hwnd );
    msg.message = msg64->message;
    msg.wParam  = msg64->wParam;
    msg.lParam  = msg64->lParam;
    msg.time    = msg64->time;
    msg.pt      = msg64->pt;
    memcpy( msg32, &msg, sizeof(msg) );
    return msg32;
}

NTSTATUS WINAPI wow64_NtUserProcessConnect(UINT* pArgs)
{  
    HANDLE ProcessHandle = get_handle(&pArgs);    
    PUSERCONNECT pUserConnect = get_ptr(&pArgs);
    ULONG Size = get_ulong(&pArgs);
    /* Copy the memory manually to prevent the kernel complaining about 
       misaligned memory. */
    USERCONNECT UserConnect;
    
    NTSTATUS Status;
    
    if (Size != sizeof(USERCONNECT) || pUserConnect == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    
    Status = NtUserProcessConnect(ProcessHandle, &UserConnect, sizeof(UserConnect));
    
    g_ServerInfo = UserConnect.siClient.psi;
    
    *pUserConnect = UserConnect;
    return Status;
}

/*
 * win32k knows the window procedures of the system classes by their addresses
 * in the 64-bit user32. For a 32-bit program they stand for the ones in the
 * 32-bit user32, wherever a window procedure goes in or out.
 */
ULONG
WndProc64To32(WNDPROC WndProc)
{
    const WNDPROC* ClientA = (const WNDPROC*)&g_ServerInfo->apfnClientA;
    const WNDPROC* ClientW = (const WNDPROC*)&g_ServerInfo->apfnClientW;
    const WNDPROC* ClientA32 = (const WNDPROC*)&apfnClientProcs32A;
    const WNDPROC* ClientW32 = (const WNDPROC*)&apfnClientProcs32W;
    ULONG i;

    if (WndProc && g_ServerInfo)
    {
        for (i = 0; i < sizeof(PFNCLIENT) / sizeof(WNDPROC); i++)
        {
            if (ClientW[i] == WndProc && ClientW32[i]) return PtrToUlong(ClientW32[i]);
            if (ClientA[i] == WndProc && ClientA32[i]) return PtrToUlong(ClientA32[i]);
        }
    }
    return PtrToUlong(WndProc);
}

WNDPROC
WndProc32To64(ULONG WndProc)
{
    const WNDPROC* ClientA = (const WNDPROC*)&g_ServerInfo->apfnClientA;
    const WNDPROC* ClientW = (const WNDPROC*)&g_ServerInfo->apfnClientW;
    const WNDPROC* ClientA32 = (const WNDPROC*)&apfnClientProcs32A;
    const WNDPROC* ClientW32 = (const WNDPROC*)&apfnClientProcs32W;
    ULONG i;

    if (WndProc && g_ServerInfo)
    {
        /* Some other entries are only DefWindowProc, too */
        if (PtrToUlong(apfnClientProcs32W.pfnDefWindowProc) == WndProc)
            return g_ServerInfo->apfnClientW.pfnDefWindowProc;
        if (PtrToUlong(apfnClientProcs32A.pfnDefWindowProc) == WndProc)
            return g_ServerInfo->apfnClientA.pfnDefWindowProc;

        for (i = 0; i < sizeof(PFNCLIENT) / sizeof(WNDPROC); i++)
        {
            if (PtrToUlong(ClientW32[i]) == WndProc && ClientW[i]) return ClientW[i];
            if (PtrToUlong(ClientA32[i]) == WndProc && ClientA[i]) return ClientA[i];
        }
    }
    return UlongToPtr(WndProc);
}

VOID
WndProcParams64To32(PWINDOWPROC_CALLBACK_ARGUMENTS CallbackArgs, 
                    PWINDOWPROC_CALLBACK_ARGUMENTS32 Arguments32)
{   
    Arguments32->Proc = WndProc64To32(CallbackArgs->Proc);
    Arguments32->IsAnsiProc = CallbackArgs->IsAnsiProc;
    Arguments32->Wnd = HandleToUlong(CallbackArgs->Wnd);
    Arguments32->Msg = CallbackArgs->Msg;
    Arguments32->wParam = CallbackArgs->wParam;
    Arguments32->lParam = (ULONG)CallbackArgs->lParam;
    Arguments32->lParamBufferSize = CallbackArgs->lParamBufferSize;
    Arguments32->Result = CallbackArgs->Result;
}
 
/* A callback with the same arguments and results in 32 and 64 bits */
static
NTSTATUS
PassUserCallback(ULONG Callback, PVOID Arguments, ULONG ArgumentLength)
{
    PVOID Result = NULL;
    ULONG ResultLength = 0;
    NTSTATUS Status;

    Status = Wow64KiUserCallbackDispatcher(Callback, Arguments, ArgumentLength,
                                           &Result, &ResultLength);
    return NtCallbackReturn(Result, ResultLength, Status);
}

/* A callback that returns one handle or LRESULT */
static
NTSTATUS
HandleUserCallback(ULONG Callback, PVOID Arguments, ULONG ArgumentLength)
{
    PVOID Result = NULL;
    ULONG ResultLength = 0;
    LONG_PTR Value = 0;
    NTSTATUS Status;

    Status = Wow64KiUserCallbackDispatcher(Callback, Arguments, ArgumentLength,
                                           &Result, &ResultLength);
    if (Result && ResultLength >= sizeof(LONG))
        Value = *(PLONG)Result;
    return NtCallbackReturn(&Value, sizeof(Value), Status);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallWindowProcFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return wow64_NtUserCallWinProc(Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallSendAsyncProcForKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PSENDASYNCPROC_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    SENDASYNCPROC_CALLBACK_ARGUMENTS32 Arguments32;

    if (ArgumentLength != sizeof(*Arguments64))
        return STATUS_INFO_LENGTH_MISMATCH;

    Arguments32.Callback = PtrToUlong(Arguments64->Callback);
    Arguments32.Wnd = HandleToUlong(Arguments64->Wnd);
    Arguments32.Msg = Arguments64->Msg;
    Arguments32.Context = (ULONG)Arguments64->Context;
    Arguments32.Result = (LONG)Arguments64->Result;
    return PassUserCallback(NumUser32CallSendAsyncProcForKernel, &Arguments32, sizeof(Arguments32));
}

NTSTATUS
WINAPI
wow64win_NtUser32LoadSysMenuTemplateForKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return HandleUserCallback(NumUser32LoadSysMenuTemplateForKernel, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32SetupDefaultCursors(PVOID Arguments, ULONG ArgumentLength)
{
    return HandleUserCallback(NumUser32SetupDefaultCursors, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallHookProcFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return wow64_NtUserCallHookProc(Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallEventProcFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PEVENTPROC_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    EVENTPROC_CALLBACK_ARGUMENTS32 Arguments32;

    if (ArgumentLength != sizeof(*Arguments64))
        return STATUS_INFO_LENGTH_MISMATCH;

    Arguments32.hook = HandleToUlong(Arguments64->hook);
    Arguments32.event = Arguments64->event;
    Arguments32.hwnd = HandleToUlong(Arguments64->hwnd);
    Arguments32.idObject = Arguments64->idObject;
    Arguments32.idChild = Arguments64->idChild;
    Arguments32.dwEventThread = Arguments64->dwEventThread;
    Arguments32.dwmsEventTime = Arguments64->dwmsEventTime;
    Arguments32.Proc = PtrToUlong(Arguments64->Proc);
    Arguments32.Mod = (INT)Arguments64->Mod;
    Arguments32.offPfn = (ULONG)Arguments64->offPfn;
    return PassUserCallback(NumUser32CallEventProcFromKernel, &Arguments32, sizeof(Arguments32));
}

NTSTATUS
WINAPI
wow64win_NtUser32CallLoadMenuFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PLOADMENU_CALLBACK_ARGUMENTS pLoadMenu;
    PLOADMENU_CALLBACK_ARGUMENTS32 pLoadMenu32;

    pLoadMenu = Arguments;
    pLoadMenu32 = Arguments;
    
    C_ASSERT(sizeof(*pLoadMenu) > sizeof(*pLoadMenu32));
    
    if (ArgumentLength < sizeof(*pLoadMenu))
    {
        return STATUS_UNSUCCESSFUL;
    }
    
    /* FIXME: check if pLoadMenu->hModule really is 64-bit USER32 */
    if ((ULONG_PTR)pLoadMenu->hModule & 0xFFFFFFFF00000000)
    {
        pLoadMenu32->hModule = hUser32;
    }
    else
    {
        pLoadMenu32->hModule = HandleToUlong(pLoadMenu->hModule);
    }
    
    pLoadMenu32->InterSource = PtrToUlong(pLoadMenu->InterSource);
    RtlMoveMemory(pLoadMenu32->MenuName, 
           pLoadMenu->MenuName, ArgumentLength 
            - sizeof(pLoadMenu->InterSource) 
            - sizeof(pLoadMenu->hModule));
    
    return HandleUserCallback(NumUser32CallLoadMenuFromKernel,
                              pLoadMenu32,
                              ArgumentLength - (sizeof(*pLoadMenu) - sizeof(*pLoadMenu32)));
}

/* 32-bit user32 reads the CLIENTINFO in the native TEB, see ntuser.h */
C_ASSERT(FIELD_OFFSET(TEB, Win32ClientInfo) == 0x800);
C_ASSERT(FIELD_OFFSET(CLIENTINFO, CallbackWnd) == 0x40);
C_ASSERT(FIELD_OFFSET(CLIENTINFO, dwHookData) == 0x68);
C_ASSERT(FIELD_OFFSET(CLIENTINFO, hKL) == 0x90);
C_ASSERT(FIELD_OFFSET(CLIENTINFO, ppi) == 0x140);

NTSTATUS
WINAPI
wow64win_NtUser32CallClientThreadSetupFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    ULONG nRetLen = 0;
    PVOID pResult;
    NTSTATUS Status;
    
    Status = Wow64KiUserCallbackDispatcher(NumUser32CallClientThreadSetupFromKernel,
                                           Arguments,
                                           ArgumentLength,
                                           &pResult,
                                           &nRetLen);

    
    NtCurrentPeb32()->GdiSharedHandleTable = PtrToUlong(NtCurrentPeb()->GdiSharedHandleTable);
    NtCurrentPeb32()->GdiDCAttributeList = NtCurrentPeb()->GdiDCAttributeList;

    return Status;
}

NTSTATUS
WINAPI
wow64win_NtUser32CallClientLoadLibraryFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
WINAPI
wow64win_NtUser32CallGetCharsetInfo(PVOID Arguments, ULONG ArgumentLength)
{
    /* Same layout in 32 and 64 bits */
    return PassUserCallback(NumUser32CallGetCharsetInfo, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallCopyImageFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PCOPYIMAGE_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    COPYIMAGE_CALLBACK_ARGUMENTS32 Arguments32;

    if (ArgumentLength != sizeof(*Arguments64))
        return STATUS_INFO_LENGTH_MISMATCH;

    Arguments32.hImage = HandleToUlong(Arguments64->hImage);
    Arguments32.uType = Arguments64->uType;
    Arguments32.cxDesired = Arguments64->cxDesired;
    Arguments32.cyDesired = Arguments64->cyDesired;
    Arguments32.fuFlags = Arguments64->fuFlags;
    return HandleUserCallback(NumUser32CallCopyImageFromKernel, &Arguments32, sizeof(Arguments32));
}

NTSTATUS
WINAPI
wow64win_NtUser32CallSetWndIconsFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    HICON Icons64[RTL_NUMBER_OF(((PSETWNDICONS_CALLBACK_ARGUMENTS32)0)->hIcon)];
    SETWNDICONS_CALLBACK_ARGUMENTS32 Icons32;
    PSETWNDICONS_CALLBACK_ARGUMENTS32 Result = NULL;
    ULONG ResultLength = 0, i;
    NTSTATUS Status;

    C_ASSERT(sizeof(Icons64) == sizeof(SETWNDICONS_CALLBACK_ARGUMENTS));

    RtlZeroMemory(&Icons32, sizeof(Icons32));
    Status = Wow64KiUserCallbackDispatcher(NumUser32CallSetWndIconsFromKernel,
                                           &Icons32, sizeof(Icons32),
                                           (PVOID*)&Result, &ResultLength);
    if (!Result || ResultLength != sizeof(*Result))
        return NtCallbackReturn(NULL, 0, NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status);

    for (i = 0; i < RTL_NUMBER_OF(Icons64); i++)
        Icons64[i] = LongToHandle(Result->hIcon[i]);
    return NtCallbackReturn(Icons64, sizeof(Icons64), Status);
}

NTSTATUS
WINAPI
wow64win_NtUser32DeliverUserAPC(PVOID Arguments, ULONG ArgumentLength)
{
    /* Same layout in 32 and 64 bits */
    return PassUserCallback(NumUser32DeliverUserAPC, Arguments, ArgumentLength);
}

static
NTSTATUS
DdeUserCallback(ULONG Callback, PVOID Arguments, ULONG ArgumentLength)
{
    PDDEPOSTGET_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    PDDEPOSTGET_CALLBACK_ARGUMENTS32 Arguments32, Result = NULL;
    ULONG DataLength, Length32, ResultLength = 0;
    NTSTATUS Status;

    if (ArgumentLength < sizeof(*Arguments64))
        return STATUS_INFO_LENGTH_MISMATCH;

    /* The data of the message follows the arguments */
    DataLength = ArgumentLength - FIELD_OFFSET(DDEPOSTGET_CALLBACK_ARGUMENTS, buffer);
    Length32 = FIELD_OFFSET(DDEPOSTGET_CALLBACK_ARGUMENTS32, buffer) + DataLength;
    Arguments32 = _alloca(Length32); /* the stack is below 4 GB */

    Arguments32->Type = Arguments64->Type;
    Arguments32->Msg.hwnd = HandleToUlong(Arguments64->hwnd);
    Arguments32->Msg.message = Arguments64->message;
    Arguments32->Msg.wParam = (ULONG)Arguments64->wParam;
    Arguments32->Msg.lParam = (LONG)Arguments64->lParam;
    Arguments32->Msg.time = Arguments64->time;
    Arguments32->Msg.pt = Arguments64->pt;
    Arguments32->size = Arguments64->size;
    Arguments32->pvData = PtrToUlong(Arguments64->pvData);
    RtlCopyMemory(Arguments32->buffer, Arguments64->buffer, DataLength);

    Status = Wow64KiUserCallbackDispatcher(Callback, Arguments32, Length32,
                                           (PVOID*)&Result, &ResultLength);
    if (!Result || ResultLength != Length32)
        return NtCallbackReturn(NULL, 0, NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status);

    /* The handlers change these */
    Arguments64->lParam = Result->Msg.lParam;
    Arguments64->size = Result->size;
    Arguments64->pvData = UlongToPtr(Result->pvData);
    return NtCallbackReturn(Arguments64, ArgumentLength, Status);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallDDEPostFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return DdeUserCallback(NumUser32CallDDEPostFromKernel, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallDDEGetFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    return DdeUserCallback(NumUser32CallDDEGetFromKernel, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallOBMFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    /* Same layout in 32 and 64 bits */
    return PassUserCallback(NumUser32CallOBMFromKernel, Arguments, ArgumentLength);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallLPKFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PLPK_CALLBACK_ARGUMENTS32 pLpk32;
    PLPK_CALLBACK_ARGUMENTS pLpk64;

    NTSTATUS Status;
    PVOID pResult;
    ULONG nRetLen;

    pLpk32 = (PLPK_CALLBACK_ARGUMENTS32)Arguments;
    pLpk64 = (PLPK_CALLBACK_ARGUMENTS)Arguments;

    pLpk32->lpString = PtrToUlong(pLpk64->lpString);
    pLpk32->hdc = HandleToUlong(pLpk64->hdc);
    pLpk32->x = pLpk64->x;
    pLpk32->y = pLpk64->y;
    pLpk32->flags = pLpk64->flags;
    pLpk32->rect = pLpk64->rect;
    pLpk32->count = pLpk64->count;
    pLpk32->bRect = pLpk64->bRect;

    Status = Wow64KiUserCallbackDispatcher(NumUser32CallLPKFromKernel,
                                           pLpk32,
                                           ArgumentLength,
                                           &pResult,
                                           &nRetLen);
    
    return NtCallbackReturn(pResult, nRetLen, Status);
}

NTSTATUS
WINAPI
wow64win_NtUser32CallUMPDFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    DPRINT1("UNHANDLED USER CALLBACK " __FILE__ ":%d\n", __LINE__);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
WINAPI
wow64win_NtUser32CallImmProcessKeyFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PIMMPROCESSKEY_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    IMMPROCESSKEY_CALLBACK_ARGUMENTS32 Arguments32;

    if (ArgumentLength != sizeof(*Arguments64))
        return STATUS_INFO_LENGTH_MISMATCH;

    Arguments32.hWnd = HandleToUlong(Arguments64->hWnd);
    Arguments32.hKL = HandleToUlong(Arguments64->hKL);
    Arguments32.vKey = Arguments64->vKey;
    Arguments32.lParam = (LONG)Arguments64->lParam;
    Arguments32.dwHotKeyID = Arguments64->dwHotKeyID;
    return PassUserCallback(NumUser32CallImmProcessKeyFromKernel, &Arguments32, sizeof(Arguments32));
}

NTSTATUS
WINAPI
wow64win_NtUser32CallImmLoadLayoutFromKernel(PVOID Arguments, ULONG ArgumentLength)
{
    PIMMLOADLAYOUT_CALLBACK_ARGUMENTS Arguments64 = Arguments;
    IMMLOADLAYOUT_CALLBACK_OUTPUT Output;
    ULONG hKL = HandleToUlong(Arguments64->hKL);
    PULONG Result = NULL;
    ULONG ResultLength = 0;
    NTSTATUS Status;

    /* IMEINFOEX: a handle, then members without pointers */
    const ULONG Rest = ALIGN_UP_BY(RTL_SIZEOF_THROUGH_FIELD(IMEINFOEX, wszImeFile), sizeof(ULONG)) +
                       sizeof(ULONG) - FIELD_OFFSET(IMEINFOEX, ImeInfo);

    Status = Wow64KiUserCallbackDispatcher(NumUser32CallImmLoadLayoutFromKernel,
                                           &hKL, sizeof(hKL),
                                           (PVOID*)&Result, &ResultLength);
    if (!Result || ResultLength < 2 * sizeof(ULONG) + Rest)
        return NtCallbackReturn(NULL, 0, NT_SUCCESS(Status) ? STATUS_UNSUCCESSFUL : Status);

    RtlZeroMemory(&Output, sizeof(Output));
    Output.ret = Result[0];
    Output.iiex.hkl = LongToHandle(Result[1]);
    RtlCopyMemory(&Output.iiex.ImeInfo, &Result[2], Rest);
    return NtCallbackReturn(&Output, sizeof(Output), Status);
}

ATOM
WINAPI
wow64_NtUserGetClassInfo(UINT* pArgs)
{
    HINSTANCE hInstance = get_ptr(&pArgs);
    UNICODE_STRING32* ClassName32 = get_ptr(&pArgs);
    WNDCLASSEXW32* lpWndClassEx32 = get_ptr(&pArgs);
    ULONG *ppszMenuName32 = get_ptr(&pArgs);
    BOOL bAnsi = get_ulong(&pArgs);
    
    UNICODE_STRING ClassName = { 0 };
    LPWSTR pszMenuName = NULL;
    WNDCLASSEXW wndClassEx = { 0 };
    
    ATOM Atom;

    wndClassEx.cbSize = sizeof(wndClassEx);
    
    unicode_str_32to64(&ClassName, ClassName32);
    Atom = NtUserGetClassInfo(hInstance, &ClassName, &wndClassEx, &pszMenuName, bAnsi);
    if (Atom == 0 && hInstance && PtrToUlong(hInstance) == hUser32)
    {
        /* win32k knows the 64-bit user32, and takes no instance for it */
        wndClassEx.cbSize = sizeof(wndClassEx);
        Atom = NtUserGetClassInfo(NULL, &ClassName, &wndClassEx, &pszMenuName, bAnsi);
    }
    if (Atom == 0)
    {
        return Atom;
    }

    lpWndClassEx32->style = wndClassEx.style;
    lpWndClassEx32->lpfnWndProc = WndProc64To32(wndClassEx.lpfnWndProc);
    lpWndClassEx32->cbClsExtra = wndClassEx.cbClsExtra;
    lpWndClassEx32->cbWndExtra = wndClassEx.cbWndExtra;
    lpWndClassEx32->hInstance = PtrToUlong(wndClassEx.hInstance);
    lpWndClassEx32->hIcon = HandleToUlong(wndClassEx.hIcon);
    lpWndClassEx32->hCursor = HandleToUlong(wndClassEx.hCursor);
    lpWndClassEx32->hbrBackground = HandleToUlong(wndClassEx.hbrBackground);
    lpWndClassEx32->lpszMenuName = PtrToUlong(wndClassEx.lpszMenuName);
    lpWndClassEx32->lpszClassName = PtrToUlong(wndClassEx.lpszClassName);
    lpWndClassEx32->hIconSm = HandleToUlong(wndClassEx.hIconSm);

    if (ppszMenuName32 != NULL)
    {
        *ppszMenuName32 = PtrToUlong(pszMenuName);
    }
    
    return Atom;
}

NTSTATUS 
WINAPI 
wow64_NtUserCallHwndLock(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    DWORD Code = get_ulong(&pArgs);

    return NtUserCallHwndLock(hWnd, Code);
}

ULONG_PTR 
WINAPI 
wow64_NtUserGetThreadState(UINT *pArgs)
{
    DWORD Routine = get_ulong(&pArgs);

    NTSTATUS Status = NtUserGetThreadState(Routine);
        
    NtCurrentTeb32()->Win32ThreadInfo = PtrToUlong(NtCurrentTeb()->Win32ThreadInfo);
    return Status;
}

NTSTATUS 
WINAPI 
wow64_NtUserInitializeClientPfnArrays(UINT *pArgs)
{
    PPFNCLIENT pProcsA32 = get_ptr(&pArgs);
    PPFNCLIENT pProcsW32 = get_ptr(&pArgs);
    PVOID      pWorkers  = get_ptr(&pArgs);
    
    hUser32 = get_ulong(&pArgs);
    
    apfnClientProcs32A = *pProcsA32;
    apfnClientProcs32W = *pProcsW32;
    
    UNREFERENCED_PARAMETER(pWorkers);
    
    /* Do not bother with calling win32k - highly unlikely that a WOW64 process 
       is the first one to call this, so this syscall is essentialy a no-op 
       anyway. */
    return STATUS_SUCCESS;
}

NTSTATUS 
WINAPI 
wow64_NtUserBuildHwndList(UINT *pArgs)
{
    HDESK hDesktop   = get_handle(&pArgs);
    HWND hParent = get_handle(&pArgs);
    BOOLEAN bChildren = get_ulong(&pArgs);
    ULONG dwThreadId = get_ulong(&pArgs);
    ULONG cHwnd = get_ulong(&pArgs);
    ULONG *phwndList32 = get_ptr(&pArgs);
    ULONG *pcHwndNeeded = get_ptr(&pArgs);

    HWND *phwndList = NULL;
    ULONG i;
    NTSTATUS Status;

    if (phwndList32 != NULL)
    {
        phwndList = Wow64AllocateTemp(cHwnd * sizeof(*phwndList));
    }
    
    Status = NtUserBuildHwndList(hDesktop, 
                                 hParent,
                                 bChildren, 
                                 dwThreadId, 
                                 cHwnd, 
                                 phwndList, 
                                 pcHwndNeeded);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    if (phwndList32 != NULL)
    {
        /* The kernel writes at most cHwnd entries into the buffer but reports
         * the full window count in *pcHwndNeeded (which may exceed cHwnd when
         * the buffer is too small).  Copy only what was actually written, or
         * we over-read the 64-bit temp and over-write the 32-bit caller buffer
         * (heap corruption).  The 32-bit caller still sees the full count in
         * *pcHwndNeeded and retries with a larger buffer, exactly as native. */
        ULONG CopyCount = (*pcHwndNeeded < cHwnd) ? *pcHwndNeeded : cHwnd;

        for (i = 0; i < CopyCount; i++)
        {
            phwndList32[i] = HandleToUlong(phwndList[i]);
        }
    }

    return Status;
}

BOOL 
WINAPI
wow64_NtUserSetWindowFNID(UINT *pArgs)
{
    HANDLE hWnd = get_handle(&pArgs);
    WORD fnId = get_ulong(&pArgs);
    
    return NtUserSetWindowFNID(hWnd, fnId);
}

BOOL
WINAPI
wow64_NtUserDefSetText(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    PLARGE_STRING32 pWindowText32 = get_ptr(&pArgs);

    LARGE_STRING WindowText;

    return NtUserDefSetText(hWnd, large_str_32to64(&WindowText, pWindowText32));
}

HBRUSH
WINAPI
wow64_NtUserGetControlColor(UINT *pArgs)
{
    HWND hwndParent = get_handle(&pArgs);
    HWND hwnd = get_handle(&pArgs);
    HDC hdc = get_handle(&pArgs);
    UINT CtlMsg = get_ulong(&pArgs);
    
    return NtUserGetControlColor(hwndParent, hwnd, hdc, CtlMsg);
}

HBRUSH
WINAPI
wow64_NtUserGetControlBrush(UINT *pArgs)
{
    HWND hwnd = get_handle(&pArgs);
    HDC hdc = get_handle(&pArgs);
    UINT CtlMsg = get_ulong(&pArgs);
    
    return NtUserGetControlBrush(hwnd, hdc, CtlMsg);
}

NTSTATUS
WINAPI
wow64_NtUserAlterWindowStyle(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    DWORD Index = get_ulong(&pArgs);
    LONG NewValue = get_ulong(&pArgs);
    
    return NtUserAlterWindowStyle(hWnd, Index, NewValue);
}

static
VOID
CursorData32To64(PCURSORDATA CursorData, const CURSORDATA32* CursorData32)
{
    CursorData->lpName = UlongToPtr(CursorData32->lpName);
    CursorData->lpModName = UlongToPtr(CursorData32->lpModName);
    CursorData->rt = CursorData32->rt;
    CursorData->dummy = CursorData32->dummy;
    CursorData->CURSORF_flags = CursorData32->CURSORF_flags;
    CursorData->xHotspot = CursorData32->xHotspot;
    CursorData->yHotspot = CursorData32->yHotspot;
    CursorData->hbmMask = UlongToHandle(CursorData32->hbmMask);
    CursorData->hbmColor = UlongToHandle(CursorData32->hbmColor);
    CursorData->hbmAlpha = UlongToHandle(CursorData32->hbmAlpha);
    CursorData->rcBounds = CursorData32->rcBounds;
    CursorData->hbmUserAlpha = UlongToHandle(CursorData32->hbmUserAlpha);
    CursorData->bpp = CursorData32->bpp;
    CursorData->cx = CursorData32->cx;
    CursorData->cy = CursorData32->cy;
    CursorData->cpcur = CursorData32->cpcur;
    CursorData->cicur = CursorData32->cicur;
    CursorData->aspcur = UlongToPtr(CursorData32->aspcur);
    CursorData->aicur = UlongToPtr(CursorData32->aicur);
    CursorData->ajifRate = UlongToPtr(CursorData32->ajifRate);
    CursorData->iicur = CursorData32->iicur;
}

NTSTATUS
WINAPI
wow64_NtUserSetCursorIconData(UINT *pArgs)
{
    HCURSOR hCursor = get_handle(&pArgs);
    PUNICODE_STRING32 pusModule32 = get_ptr(&pArgs);
    PUNICODE_STRING32 pusResName32 = get_ptr(&pArgs);
    PCURSORDATA32 pCursorData32 = get_ptr(&pArgs);
    UNICODE_STRING usModule, usResName;
    CURSORDATA CursorData;
    UINT i;

    CursorData32To64(&CursorData, pCursorData32);

    /* The frames of an animated cursor. Their number is checked by win32k. */
    if ((CursorData.CURSORF_flags & CURSORF_ACON) && CursorData.aspcur)
    {
        const CURSORDATA32* Frames32 = UlongToPtr(pCursorData32->aspcur);
        PCURSORDATA Frames;

        if (CursorData.cpcur > MAXLONG / sizeof(*Frames))
        {
            set_last_error32(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        Frames = Wow64AllocateTemp(CursorData.cpcur * sizeof(*Frames));
        for (i = 0; i < CursorData.cpcur; i++)
            CursorData32To64(&Frames[i], &Frames32[i]);
        CursorData.aspcur = Frames;
    }

    return NtUserSetCursorIconData(hCursor,
                                   unicode_str_32to64(&usModule, pusModule32),
                                   unicode_str_32to64(&usResName, pusResName32),
                                   &CursorData);
}

HMONITOR 
WINAPI
wow64_NtUserMonitorFromRect(UINT *pArgs)
{
    LPCRECT pRect = get_ptr(&pArgs);
    DWORD dwFlags = get_ulong(&pArgs);
    
    return NtUserMonitorFromRect(pRect, dwFlags);
}

NTSTATUS 
WINAPI
wow64_NtUserGetMonitorInfo(UINT *pArgs)
{
    HANDLE hMonitor = get_handle(&pArgs);
    LPMONITORINFO lpMi = get_ptr(&pArgs);
    
    return NtUserGetMonitorInfo(hMonitor, lpMi);
}

NTSTATUS 
WINAPI 
wow64_NtUserSetScrollBarInfo(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    LONG id = get_ulong(&pArgs);
    SETSCROLLBARINFO *pInfo = get_ptr(&pArgs);

    return NtUserSetScrollBarInfo(hWnd, id, pInfo);
}

BOOL
WINAPI
wow64_NtUserSBGetParms(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    int fnBar = get_ulong(&pArgs);
    PSBDATA pSBData = get_ptr(&pArgs);
    LPSCROLLINFO lpSi = get_ptr(&pArgs);
    
    return NtUserSBGetParms(hWnd, fnBar, pSBData, lpSi);
}

HMONITOR
NTAPI
wow64_NtUserMonitorFromWindow(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    DWORD dwFlags = get_ulong(&pArgs);
    
    return NtUserMonitorFromWindow(hWnd, dwFlags);
}

ULONG 
WINAPI 
wow64_NtUserDeferWindowPos(UINT *pArgs)
{
    HDWP WinPosInfo = get_handle(&pArgs);
    HWND Wnd = get_handle(&pArgs);
    HWND WndInsertAfter = get_handle(&pArgs);
    int x = get_ulong(&pArgs);
    int y = get_ulong(&pArgs);
    int cx = get_ulong(&pArgs);
    int cy = get_ulong(&pArgs);
    UINT Flags = get_ulong(&pArgs);
    HDWP Result;

    Result = NtUserDeferWindowPos(WinPosInfo,
                                  Wnd,
                                  WndInsertAfter,
                                  x,
                                  y,
                                  cx,
                                  cy,
                                  Flags);
    
    return HandleToUlong(Result);
}

UINT
NTAPI
wow64_NtUserRegisterWindowMessage(UINT* pArgs)
{
    PUNICODE_STRING32 pMessageName32 = get_ptr(&pArgs);
    UNICODE_STRING MessageName;
    
    return NtUserRegisterWindowMessage(unicode_str_32to64(&MessageName, 
                                                          pMessageName32));
}

DWORD
NTAPI
wow64_NtUserQueryWindow(UINT* pArgs)
{
    HANDLE hWindow = get_handle(&pArgs);
    DWORD nIndex = get_ulong(&pArgs);

    return (DWORD)NtUserQueryWindow(hWindow, nIndex);
}

NTSTATUS
NTAPI
wow64_NtUserGetGuiResources(UINT* pArgs)
{
    HANDLE hProcess = get_handle(&pArgs);
    DWORD uiFlags = get_ulong(&pArgs);

    return NtUserGetGuiResources(hProcess, uiFlags);
}

HANDLE
NTAPI
wow64_NtUserGetClipboardData(UINT *pArgs)
{
    ULONG ulFormat = get_ulong(&pArgs);
    PGETCLIPBDATA32 pClipData32 = get_ptr(&pArgs);

    GETCLIPBDATA ClipData = { 0 };
    HANDLE Result;

    ClipData.uFmtRet = pClipData32->uFmtRet;
    ClipData.fGlobalHandle = pClipData32->fGlobalHandle;
    ClipData.hLocale = UlongToHandle(pClipData32->hLocale);

    Result = NtUserGetClipboardData(ulFormat, &ClipData);

    pClipData32->uFmtRet = ClipData.uFmtRet;
    pClipData32->fGlobalHandle = ClipData.fGlobalHandle;
    pClipData32->hLocale = HandleToUlong(ClipData.hLocale);

    return Result;
}

HANDLE
NTAPI
wow64_NtUserSetClipboardData(UINT *pArgs)
{
    ULONG ulFormat = get_ulong(&pArgs);
    HANDLE hMem = get_handle(&pArgs);
    PSETCLIPBDATA pClipData = get_ptr(&pArgs);

    return NtUserSetClipboardData(ulFormat, hMem, pClipData);
}

NTSTATUS
NTAPI
wow64_NtUserCreateLocalMemHandle(UINT* pArgs)
{
    HANDLE hMem = get_handle(&pArgs);
    PVOID pData32 = get_ptr(&pArgs);
    DWORD cbData32 = get_ulong(&pArgs);
    PDWORD pcbData = get_ptr(&pArgs);

    return NtUserCreateLocalMemHandle(hMem, pData32, cbData32, pcbData);
}

HANDLE
NTAPI
wow64_NtUserConvertMemHandle(UINT* pArgs)
{
    PVOID pData = get_ptr(&pArgs);
    DWORD cbData = get_ulong(&pArgs);

    return NtUserConvertMemHandle(pData, cbData);
}

HDC 
WINAPI 
wow64_NtGdiGetDCforBitmap(UINT *pArgs)
{
    HBITMAP hBitmap = get_handle(&pArgs);

    return NtGdiGetDCforBitmap(hBitmap);
}

NTSTATUS 
WINAPI 
wow64_NtUserGetKeyboardLayoutName(UINT *pArgs)
{
    PUNICODE_STRING32 pName32 = get_ptr(&pArgs);
    UNICODE_STRING Name;

    return NtUserGetKeyboardLayoutName(unicode_str_32to64(&Name, pName32));
}

NTSTATUS
WINAPI 
wow64_NtUserSetImeHotKey(UINT *pArgs)
{
    DWORD dwHotkeyId = get_ulong(&pArgs);
    UINT uModifiers = get_ulong(&pArgs);
    UINT uVirtualKey = get_ulong(&pArgs);
    HKL hKl = get_handle(&pArgs);
    DWORD dwAction = get_ulong(&pArgs);
    
    return NtUserSetImeHotKey(dwHotkeyId, uModifiers, uVirtualKey, hKl, dwAction);
}

typedef struct _KBDTABLE_MULTI_EX32
{
    KBDTABLE_MULTI Multi;
    WCHAR szRealDllName[MAX_LAYOUT_FILENAME];
    struct
    {
        ULONG hFile;
        ULONG offTable;
    } AuxEntries[KBDTABLE_MULTI_MAX];
} KBDTABLE_MULTI_EX32, *PKBDTABLE_MULTI_EX32;

/* Offset of what a function of a keyboard layout DLL returns, 0 if there is none */
static
BOOL
GetLayoutTableOffset(
    _In_ PVOID DllBase,
    _In_ PCSTR FunctionName,
    _Out_ PUSHORT Offset)
{
    PVOID (WINAPI *GetTable)(VOID);
    ANSI_STRING Name;
    ULONG_PTR Value;

    *Offset = 0;
    RtlInitAnsiString(&Name, FunctionName);
    if (!NT_SUCCESS(LdrGetProcedureAddress(DllBase, &Name, 0, (PVOID*)&GetTable)))
        return TRUE;

    Value = (ULONG_PTR)GetTable() - (ULONG_PTR)DllBase;
    if (Value == 0 || Value > MAXUSHORT)
        return FALSE;

    *Offset = (USHORT)Value;
    return TRUE;
}

/*
 * win32k needs the 64-bit file of a keyboard layout: the tables in the 32-bit
 * one have 32-bit pointers. Open the file with the same name in system32, and
 * get the offsets of its tables. Returns NULL on failure.
 */
static
HANDLE
OpenNativeKeyboardLayout(
    _In_ HANDLE hFile32,
    _Out_ PULONG poffTable)
{
    struct
    {
        FILE_NAME_INFORMATION Info;
        WCHAR Buffer[MAX_PATH];
    } Name;
    WCHAR Path[MAX_PATH + 32];
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING DosPath, NtPath;
    USHORT MainOffset, NlsOffset;
    PWCHAR FileName, End;
    HANDLE hFile = NULL;
    PVOID DllBase;
    NTSTATUS Status;
    BOOL Success;

    Status = NtQueryInformationFile(hFile32, &IoStatusBlock, &Name,
                                    sizeof(Name) - sizeof(WCHAR), FileNameInformation);
    if (!NT_SUCCESS(Status))
        goto Failure;

    /* The name without the directory */
    End = &Name.Info.FileName[Name.Info.FileNameLength / sizeof(WCHAR)];
    for (FileName = End; FileName > Name.Info.FileName && FileName[-1] != L'\\'; FileName--)
        ;
    if (End - FileName >= MAX_LAYOUT_FILENAME)
    {
        Status = STATUS_INVALID_PARAMETER;
        goto Failure;
    }
    *End = UNICODE_NULL;

    wcscpy(Path, L"\\??\\");
    wcscat(Path, SharedUserData->NtSystemRoot);
    wcscat(Path, L"\\system32\\");
    wcscat(Path, FileName);
    RtlInitUnicodeString(&NtPath, Path);
    RtlInitUnicodeString(&DosPath, Path + 4);

    Status = LdrLoadDll(NULL, NULL, &DosPath, &DllBase);
    if (!NT_SUCCESS(Status))
        goto Failure;

    Success = GetLayoutTableOffset(DllBase, "KbdLayerDescriptor", &MainOffset) &&
              GetLayoutTableOffset(DllBase, "KbdNlsLayerDescriptor", &NlsOffset) &&
              MainOffset != 0;
    LdrUnloadDll(DllBase);
    if (!Success)
    {
        Status = STATUS_INVALID_IMAGE_FORMAT;
        goto Failure;
    }

    InitializeObjectAttributes(&ObjectAttributes, &NtPath, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&hFile,
                        FILE_GENERIC_READ,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
        goto Failure;

    *poffTable = MAKELONG(MainOffset, NlsOffset);
    return hFile;

Failure:
    DPRINT1("No 64-bit keyboard layout for file %p, Status 0x%lx\n", hFile32, Status);
    RtlSetLastWin32ErrorAndNtStatusFromNtStatus(Status);
    return NULL;
}

HKL
WINAPI
wow64_NtUserLoadKeyboardLayoutEx(UINT *pArgs)
{
    HANDLE hFile32 = get_handle(&pArgs);
    DWORD offTable = get_ulong(&pArgs);
    PKBDTABLE_MULTI_EX32 pMulti32 = get_ptr(&pArgs);
    HKL hOldKl = get_handle(&pArgs);
    PUNICODE_STRING32 pusKLID32 = get_ptr(&pArgs);
    DWORD dwNewKl = get_ulong(&pArgs);
    UINT Flags = get_ulong(&pArgs);

    UNICODE_STRING usKLID;
    KBDTABLE_MULTI_EX Multi;
    HANDLE hFile = NULL;
    HKL hKl = NULL;
    ULONG i;

    RtlZeroMemory(&Multi, sizeof(Multi));

    if (hFile32)
    {
        hFile = OpenNativeKeyboardLayout(hFile32, &offTable);
        if (!hFile)
            return NULL;
    }

    if (pMulti32)
    {
        Multi.Multi = pMulti32->Multi;
        RtlCopyMemory(Multi.szRealDllName, pMulti32->szRealDllName, sizeof(Multi.szRealDllName));
        for (i = 0; i < Multi.Multi.nTables && i < KBDTABLE_MULTI_MAX; i++)
        {
            /* user32 goes on without a file that it cannot open */
            if (pMulti32->AuxEntries[i].hFile)
            {
                Multi.AuxEntries[i].hFile = OpenNativeKeyboardLayout(LongToHandle(pMulti32->AuxEntries[i].hFile),
                                                                     &Multi.AuxEntries[i].offTable);
            }
        }
    }

    hKl = NtUserLoadKeyboardLayoutEx(hFile, offTable, pMulti32 ? &Multi : NULL, hOldKl,
                                     unicode_str_32to64(&usKLID, pusKLID32),
                                     dwNewKl, Flags);

    if (hFile)
        NtClose(hFile);
    for (i = 0; i < KBDTABLE_MULTI_MAX; i++)
    {
        if (Multi.AuxEntries[i].hFile)
            NtClose(Multi.AuxEntries[i].hFile);
    }

    return hKl;
}

LONG
NTAPI
wow64_NtGdiGetFontFamilyInfo(UINT *pArgs)
{
    HDC hDc = get_handle(&pArgs);
    /* The memory layout of below types seems to be the same for 32-bit and 64-bit */
    const LOGFONTW *pLogFont = get_ptr(&pArgs);
    PFONTFAMILYINFO pInfo = get_ptr(&pArgs);
    PLONG pInfoCount = get_ptr(&pArgs);

    return NtGdiGetFontFamilyInfo(hDc, pLogFont, pInfo, pInfoCount);
}

BOOL
NTAPI
wow64_NtUserWaitMessage(UINT *pArgs)
{
    return NtUserWaitMessage();
}

/* Returns the wait result (0, WAIT_TIMEOUT, WAIT_FAILED), not a status */
NTSTATUS
WINAPI
wow64_NtUserWaitForInputIdle(UINT *pArgs)
{
    HANDLE hProcess = get_handle(&pArgs);
    DWORD dwMilliseconds = get_ulong(&pArgs);
    BOOL bSharedWow = get_ulong(&pArgs);

    return (NTSTATUS)NtUserWaitForInputIdle(hProcess, dwMilliseconds, bSharedWow);
}

BOOL
NTAPI
wow64_NtUserGetUpdateRgn(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    HRGN hRgn = get_handle(&pArgs);
    BOOL bErase = get_ulong(&pArgs);
    
    return NtUserGetUpdateRgn(hWnd, hRgn, bErase);
}

BOOL
NTAPI
wow64_NtUserGetUpdateRect(UINT *pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    LPRECT pUnsafeRect = get_ptr(&pArgs);
    BOOL bErase = get_ulong(&pArgs);
    
    return NtUserGetUpdateRect(hWnd, pUnsafeRect, bErase);
}

UINT
NTAPI
wow64_NtUserGetCaretBlinkTime(UINT* pArgs)
{
    return NtUserGetCaretBlinkTime();
}

BOOL
NTAPI
wow64_NtUserSetKeyboardState(UINT* pArgs)
{
    LPBYTE lpKeyState = get_ptr(&pArgs);
    
    return NtUserSetKeyboardState(lpKeyState);
}

BOOL
NTAPI
wow64_NtUserUnregisterClass(UINT* pArgs)
{
    PUNICODE_STRING32 pClassName32 = get_ptr(&pArgs);
    HINSTANCE hInstance = get_handle(&pArgs);
    PCLSMENUNAME32 pClassMenuName32 = get_ptr(&pArgs);;
    
    UNICODE_STRING ClassName;
    CLSMENUNAME ClassMenuName;
    
    if (!NtUserUnregisterClass(unicode_str_32to64(&ClassName, pClassName32),
                               hInstance,
                               &ClassMenuName))
    {
        return FALSE;
    }
    
    pClassMenuName32->pszClientAnsiMenuName = PtrToUlong(ClassMenuName.pszClientAnsiMenuName);
    pClassMenuName32->pwszClientUnicodeMenuName = PtrToUlong(ClassMenuName.pwszClientUnicodeMenuName);
    pClassMenuName32->pusMenuName = PtrToUlong(ClassMenuName.pusMenuName);

    return TRUE;
}

ULONG
NTAPI
wow64_NtUserGetSystemMenu(UINT* pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    BOOL bRevert = get_ulong(&pArgs);
    
    return HandleToUlong(NtUserGetSystemMenu(hWnd, bRevert));
}

ULONG
NTAPI
wow64_NtUserGetForegroundWindow(UINT* pArgs)
{
    return HandleToUlong(NtUserGetForegroundWindow());
}

DWORD
NTAPI
wow64_NtUserSetThreadState(UINT* pArgs)
{
    DWORD dwSet = get_ulong(&pArgs);
    DWORD dwFlags = get_ulong(&pArgs);
    
    return NtUserSetThreadState(dwSet, dwFlags);
}

BOOL
NTAPI
wow64_NtUserGetComboBoxInfo(UINT* pArgs)
{
    HWND hWnd = get_handle(&pArgs);
    PCOMBOBOXINFO32 pcbi32 = get_ptr(&pArgs);
    COMBOBOXINFO cbi;
    
    cbi.cbSize = sizeof(cbi);

    if (!NtUserGetComboBoxInfo(hWnd, &cbi))
    {
        return FALSE;
    }
    
    pcbi32->rcItem = cbi.rcItem;
    pcbi32->rcButton = cbi.rcButton;
    pcbi32->stateButton = cbi.stateButton;
    pcbi32->hwndCombo = HandleToUlong(cbi.hwndCombo);
    pcbi32->hwndItem = HandleToUlong(cbi.hwndItem);
    pcbi32->hwndList = HandleToUlong(cbi.hwndList);

    return TRUE;
}


DWORD
NTAPI
wow64_NtGdiGetCharSet(UINT* pArgs)
{
    HDC hDc = get_handle(&pArgs);
    
    return NtGdiGetCharSet(hDc);
}