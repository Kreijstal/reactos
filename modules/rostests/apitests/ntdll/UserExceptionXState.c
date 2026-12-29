/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for the extended processor state of user mode exceptions
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#ifdef _M_AMD64

/* void Raise(const ULONG In[8], ULONG Out[8]) */
static const UCHAR RaiseCode[] =
{
    0xC5, 0xFC, 0x10, 0x09,                 /* vmovups ymm1, [rcx] */
    0x0F, 0x0B,                             /* ud2 */
    0xC5, 0xFC, 0x11, 0x0A,                 /* vmovups [rdx], ymm1 */
    0xC5, 0xF8, 0x77,                       /* vzeroupper */
    0xC3                                    /* ret */
};
#define UD2_OFFSET 4

/* void Spoil(const ULONG In[8]) */
static const UCHAR SpoilCode[] =
{
    0xC5, 0xFC, 0x10, 0x09,                 /* vmovups ymm1, [rcx] */
    0xC3                                    /* ret */
};

typedef void (*PRAISE)(const ULONG *In, ULONG *Out);
typedef void (*PSPOIL)(const ULONG *In);

static const ULONG Values[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
static const ULONG Others[8] = { 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18 };

static PUCHAR Code;
static PSPOIL Spoil;
static BOOLEAN Change;
static ULONG Calls;

static
LONG
WINAPI
Handler(
    _In_ PEXCEPTION_POINTERS Pointers)
{
    PCONTEXT Context = Pointers->ContextRecord;
    PCONTEXT_EX ContextEx = (PCONTEXT_EX)(Context + 1);
    PXSAVE_AREA_HEADER XState;
    PULONG Upper;

    if ((PUCHAR)Context->Rip != Code + UD2_OFFSET)
        return EXCEPTION_CONTINUE_SEARCH;

    Calls++;
    Context->Rip += 2;

    ok((Context->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE,
       "ContextFlags is 0x%lx\n", Context->ContextFlags);
    if ((Context->ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE)
    {
        ok(ContextEx->XState.Length >= sizeof(XSAVE_AREA_HEADER) + 16 * sizeof(M128A),
           "The length is %lu\n", ContextEx->XState.Length);
        ok(ContextEx->All.Offset == -(LONG)sizeof(CONTEXT), "All.Offset is %ld\n", ContextEx->All.Offset);
        ok(ContextEx->All.Length == sizeof(CONTEXT) + ContextEx->XState.Offset + ContextEx->XState.Length,
           "All.Length is %lu\n", ContextEx->All.Length);

        XState = (PXSAVE_AREA_HEADER)((PUCHAR)ContextEx + ContextEx->XState.Offset);
        ok(((ULONG_PTR)XState & 63) == 0, "The state is at %p\n", XState);
        ok((XState->Mask & XSTATE_MASK_GSSE) != 0, "The mask is 0x%I64x\n", XState->Mask);

        /* The AVX state is the first one in both layouts */
        Upper = (PULONG)(XState + 1) + 4;
        ok(RtlEqualMemory(Upper, &Values[4], 16), "The context has %lx %lx %lx %lx\n",
           Upper[0], Upper[1], Upper[2], Upper[3]);
        if (Change)
            RtlCopyMemory(Upper, &Others[4], 16);
    }

    Spoil(Others);
    return EXCEPTION_CONTINUE_EXECUTION;
}

START_TEST(UserExceptionXState)
{
    PVOID Registration;
    ULONG Out[8];

    if (!(SharedUserData->XState.EnabledFeatures & XSTATE_MASK_GSSE))
    {
        skip("No AVX\n");
        return;
    }

    Code = VirtualAlloc(NULL, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    ok(Code != NULL, "VirtualAlloc failed with %lu\n", GetLastError());
    if (!Code)
        return;
    RtlCopyMemory(Code, RaiseCode, sizeof(RaiseCode));
    RtlCopyMemory(Code + 64, SpoilCode, sizeof(SpoilCode));
    Spoil = (PSPOIL)(ULONG_PTR)(Code + 64);

    Registration = AddVectoredExceptionHandler(TRUE, Handler);
    ok(Registration != NULL, "No handler\n");
    if (Registration)
    {
        /* The registers are the same after the handler, whatever it does with them */
        RtlZeroMemory(Out, sizeof(Out));
        ((PRAISE)(ULONG_PTR)Code)(Values, Out);
        ok(Calls == 1, "%lu calls\n", Calls);
        ok(RtlEqualMemory(Out, Values, 16), "Lower half: %lx %lx %lx %lx\n", Out[0], Out[1], Out[2], Out[3]);
        ok(RtlEqualMemory(&Out[4], &Values[4], 16), "Upper half: %lx %lx %lx %lx\n", Out[4], Out[5], Out[6], Out[7]);

        /* It can change them in the context */
        Change = TRUE;
        RtlZeroMemory(Out, sizeof(Out));
        ((PRAISE)(ULONG_PTR)Code)(Values, Out);
        ok(Calls == 2, "%lu calls\n", Calls);
        ok(RtlEqualMemory(Out, Values, 16), "Lower half: %lx %lx %lx %lx\n", Out[0], Out[1], Out[2], Out[3]);
        ok(RtlEqualMemory(&Out[4], &Others[4], 16), "Upper half: %lx %lx %lx %lx\n", Out[4], Out[5], Out[6], Out[7]);

        RemoveVectoredExceptionHandler(Registration);
    }
    VirtualFree(Code, 0, MEM_RELEASE);
}

#else

START_TEST(UserExceptionXState)
{
    skip("Only for x64\n");
}

#endif
