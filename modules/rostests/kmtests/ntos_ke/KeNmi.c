/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for NMI callbacks
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

#ifdef _M_AMD64

#define ROUNDS 200

typedef VOID (NTAPI *PHAL_SEND_NMI)(KAFFINITY TargetSet);

static volatile LONG Calls[MAXIMUM_PROCESSORS];
static volatile LONG LateCalls, HandledSeen;

/* Registered first, so called last */
static
BOOLEAN
NTAPI
LastCallback(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Handled)
{
    UNREFERENCED_PARAMETER(Context);

    InterlockedIncrement(&LateCalls);
    if (Handled)
        InterlockedIncrement(&HandledSeen);
    /* It is handled all the same */
    return FALSE;
}

static
BOOLEAN
NTAPI
FirstCallback(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Handled)
{
    UNREFERENCED_PARAMETER(Handled);

    if (Context != (PVOID)Calls)
        return FALSE;
    InterlockedIncrement(&Calls[KeGetCurrentProcessorNumber()]);
    return TRUE;
}

START_TEST(KeNmi)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"HalSendNMI");
    PHAL_SEND_NMI SendNmi;
    PVOID First, Last;
    ULONG Processor, Round, Current, Spin;
    LONG Sent = 0;
    KIRQL OldIrql;
    NTSTATUS Status;

    SendNmi = (PHAL_SEND_NMI)MmGetSystemRoutineAddress(&Name);
    if (skip(SendNmi != NULL, "No HalSendNMI\n"))
        return;

    Last = KeRegisterNmiCallback(LastCallback, NULL);
    First = KeRegisterNmiCallback(FirstCallback, (PVOID)Calls);
    ok(Last != NULL && First != NULL, "Callbacks %p and %p\n", Last, First);

    if (Last != NULL && First != NULL)
    {
        for (Processor = 0; Processor < (ULONG)KeNumberProcessors; Processor++)
        {
            for (Round = 0; Round < ROUNDS; Round++)
            {
                /* Not to ourselves, see KiAllowFreeze */
                KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
                Current = KeGetCurrentProcessorNumber();
                if (Current != Processor)
                {
                    Sent++;
                    SendNmi((KAFFINITY)1 << Processor);
                    /* A second one that comes too early would be merged */
                    for (Spin = 0; LateCalls != Sent && Spin < 100000; Spin++)
                        KeStallExecutionProcessor(10);
                }
                KeLowerIrql(OldIrql);
                if (LateCalls != Sent)
                    break;
            }
            ok_eq_long(LateCalls, Sent);
            if (LateCalls != Sent)
                break;
        }
        ok_eq_long(HandledSeen, Sent);
        for (Round = 0, Processor = 0; Processor < (ULONG)KeNumberProcessors; Processor++)
            Round += Calls[Processor];
        ok_eq_ulong(Round, (ULONG)Sent);
        trace("%ld NMIs\n", Sent);
    }

    if (First != NULL)
    {
        Status = KeDeregisterNmiCallback(First);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
    if (Last != NULL)
    {
        Status = KeDeregisterNmiCallback(Last);
        ok_eq_hex(Status, STATUS_SUCCESS);
    }
}

#else

START_TEST(KeNmi)
{
    skip(FALSE, "Only for amd64\n");
}

#endif
