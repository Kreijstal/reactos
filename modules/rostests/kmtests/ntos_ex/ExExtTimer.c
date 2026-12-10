/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite executive timer (EX_TIMER) test
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

typedef PEX_TIMER (NTAPI *PFN_EX_ALLOCATE_TIMER)(PEXT_CALLBACK, PVOID, ULONG);
typedef BOOLEAN (NTAPI *PFN_EX_SET_TIMER)(PEX_TIMER, LONGLONG, LONGLONG, PEXT_SET_PARAMETERS);
typedef BOOLEAN (NTAPI *PFN_EX_CANCEL_TIMER)(PEX_TIMER, PEXT_CANCEL_PARAMETERS);
typedef BOOLEAN (NTAPI *PFN_EX_DELETE_TIMER)(PEX_TIMER, BOOLEAN, BOOLEAN, PEXT_DELETE_PARAMETERS);

static PFN_EX_ALLOCATE_TIMER pExAllocateTimer;
static PFN_EX_SET_TIMER pExSetTimer;
static PFN_EX_CANCEL_TIMER pExCancelTimer;
static PFN_EX_DELETE_TIMER pExDeleteTimer;

typedef struct _TIMER_CONTEXT
{
    KEVENT Event;
    volatile LONG Count;
    LONG Target;
    KIRQL Irql;
    PEX_TIMER Timer;
} TIMER_CONTEXT, *PTIMER_CONTEXT;

static
VOID
NTAPI
TimerCallback(
    _In_ PEX_TIMER Timer,
    _In_opt_ PVOID Context)
{
    PTIMER_CONTEXT Ctx = Context;

    Ctx->Irql = KeGetCurrentIrql();
    Ctx->Timer = Timer;
    if (InterlockedIncrement(&Ctx->Count) == Ctx->Target)
        KeSetEvent(&Ctx->Event, IO_NO_INCREMENT, FALSE);
}

static
VOID
NTAPI
DeleteCallback(
    _In_opt_ PVOID Context)
{
    InterlockedIncrement(Context);
}

static
VOID
TestOneShot(VOID)
{
    TIMER_CONTEXT Ctx;
    LARGE_INTEGER Timeout;
    PEX_TIMER Timer;
    NTSTATUS Status;

    RtlZeroMemory(&Ctx, sizeof(Ctx));
    KeInitializeEvent(&Ctx.Event, NotificationEvent, FALSE);
    Ctx.Target = 1;
    Ctx.Irql = PASSIVE_LEVEL;

    Timer = pExAllocateTimer(TimerCallback, &Ctx, EX_TIMER_NOTIFICATION);
    ok(Timer != NULL, "ExAllocateTimer failed\n");
    if (Timer == NULL)
        return;

    /* 20 ms relative */
    ok_bool_false(pExSetTimer(Timer, -200000LL, 0, NULL), "ExSetTimer on an idle timer returned");
    Timeout.QuadPart = -50000000LL;
    Status = KeWaitForSingleObject(&Ctx.Event, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_long(Ctx.Count, 1L);
    ok_eq_uint(Ctx.Irql, DISPATCH_LEVEL);
    ok_eq_pointer(Ctx.Timer, Timer);

    /* An expired one-shot timer has nothing to cancel */
    ok_bool_false(pExCancelTimer(Timer, NULL), "ExCancelTimer after expiry returned");
    ok_bool_false(pExDeleteTimer(Timer, TRUE, TRUE, NULL), "ExDeleteTimer after expiry returned");
}

static
VOID
TestPeriodic(VOID)
{
    TIMER_CONTEXT Ctx;
    LARGE_INTEGER Timeout;
    PEX_TIMER Timer;
    NTSTATUS Status;

    RtlZeroMemory(&Ctx, sizeof(Ctx));
    KeInitializeEvent(&Ctx.Event, NotificationEvent, FALSE);
    Ctx.Target = 3;

    Timer = pExAllocateTimer(TimerCallback, &Ctx, 0);
    ok(Timer != NULL, "ExAllocateTimer failed\n");
    if (Timer == NULL)
        return;

    /* 10 ms, then every 10 ms (100 ns units) */
    pExSetTimer(Timer, -100000LL, 100000LL, NULL);
    Timeout.QuadPart = -50000000LL;
    Status = KeWaitForSingleObject(&Ctx.Event, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok(Ctx.Count >= 3, "Count = %ld\n", Ctx.Count);

    /* A periodic timer stays queued */
    ok_bool_true(pExCancelTimer(Timer, NULL), "ExCancelTimer on a periodic timer returned");
    ok_bool_false(pExDeleteTimer(Timer, TRUE, TRUE, NULL), "ExDeleteTimer after cancel returned");
}

static
VOID
TestDeletePending(VOID)
{
    EXT_DELETE_PARAMETERS Params;
    TIMER_CONTEXT Ctx;
    volatile LONG Deleted = 0;
    PEX_TIMER Timer;

    RtlZeroMemory(&Ctx, sizeof(Ctx));
    KeInitializeEvent(&Ctx.Event, NotificationEvent, FALSE);
    Ctx.Target = 1;

    Timer = pExAllocateTimer(TimerCallback, &Ctx, 0);
    ok(Timer != NULL, "ExAllocateTimer failed\n");
    if (Timer == NULL)
        return;

    /* 30 s: still pending when it is deleted */
    pExSetTimer(Timer, -300000000LL, 0, NULL);

    RtlZeroMemory(&Params, sizeof(Params));
    Params.DeleteCallback = DeleteCallback;
    Params.DeleteContext = (PVOID)&Deleted;
    ok_bool_true(pExDeleteTimer(Timer, TRUE, TRUE, &Params), "ExDeleteTimer on a pending timer returned");
    ok_eq_long(Deleted, 1L);
    ok_eq_long(Ctx.Count, 0L);
}

START_TEST(ExExtTimer)
{
    pExAllocateTimer = (PFN_EX_ALLOCATE_TIMER)KmtGetSystemRoutineAddress(L"ExAllocateTimer");
    pExSetTimer = (PFN_EX_SET_TIMER)KmtGetSystemRoutineAddress(L"ExSetTimer");
    pExCancelTimer = (PFN_EX_CANCEL_TIMER)KmtGetSystemRoutineAddress(L"ExCancelTimer");
    pExDeleteTimer = (PFN_EX_DELETE_TIMER)KmtGetSystemRoutineAddress(L"ExDeleteTimer");

    /* Executive timers are new in Windows 8.1 */
    if (GetNTVersion() < _WIN32_WINNT_WINBLUE)
    {
        ok(pExAllocateTimer == NULL, "ExAllocateTimer is exported before Windows 8.1\n");
        return;
    }

    ok(pExAllocateTimer != NULL, "ExAllocateTimer is not exported\n");
    ok(pExSetTimer != NULL, "ExSetTimer is not exported\n");
    ok(pExCancelTimer != NULL, "ExCancelTimer is not exported\n");
    ok(pExDeleteTimer != NULL, "ExDeleteTimer is not exported\n");
    if (!pExAllocateTimer || !pExSetTimer || !pExCancelTimer || !pExDeleteTimer)
        return;

    TestOneShot();
    TestPeriodic();
    TestDeletePending();
}
