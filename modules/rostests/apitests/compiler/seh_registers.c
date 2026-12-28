/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Tests that exception handlers see the variables of their function
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <pseh/pseh2.h>

#define TEST_MAGIC      0x12345678
#define TEST_EXCEPTION  0xE0001234

/*
 * A handler has to find the values of the variables, wherever the compiler
 * keeps them. It must not trust the registers: at that point they belong to
 * the dispatcher.
 */

typedef struct _TEST_CONTEXT
{
    ULONG Magic;
    ULONG Entered;
    ULONG Left;
    ULONG Limit;
} TEST_CONTEXT, *PTEST_CONTEXT;

static
DECLSPEC_NOINLINE
BOOL
ReadItem(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    PVOID *Item)
{
    Context->Entered++;
    *Item = Items + Offset;
    return Offset < Context->Limit;
}

static
DECLSPEC_NOINLINE
ULONG
LeaveByFinally(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    PVOID Item = NULL;
    ULONG Result = Offset * 32;

    _SEH2_TRY
    {
        ULONG i;

        for (i = 0; i < Needed; i++)
        {
            if (!ReadItem(Context, Items, Offset + i, &Item))
                RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        }
    }
    _SEH2_FINALLY
    {
        if (Item != NULL)
        {
            if (Context->Magic == TEST_MAGIC)
                Context->Left++;
            Item = NULL;
        }
    }
    _SEH2_END;

    Items[1] = Result + Needed;
    return Result;
}

static
DECLSPEC_NOINLINE
ULONG
LeaveByTwoFinally(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    PVOID Item = NULL;
    ULONG Result = Offset * 32 + Needed;
    ULONG i;

    _SEH2_TRY
    {
        _SEH2_TRY
        {
            for (i = 0; i < Needed; i++)
            {
                if (!ReadItem(Context, Items, Offset + i, &Item))
                    RaiseException(TEST_EXCEPTION, 0, 0, NULL);
            }
        }
        _SEH2_FINALLY
        {
            if (Context->Magic == TEST_MAGIC && Result == Offset * 32 + Needed)
                Context->Left++;
        }
        _SEH2_END;

        Items[0] = Result;
    }
    _SEH2_FINALLY
    {
        if (Context->Magic == TEST_MAGIC && Items[2] == TEST_MAGIC)
            Context->Left++;
    }
    _SEH2_END;

    Items[1] = Result + Needed;
    return Result;
}

/* A variable that is in a register all the time, as in many drivers */
static
DECLSPEC_NOINLINE
ULONG
LeaveInRegisters(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    PVOID Item;
    ULONG Size = 0;
    ULONG Result = 0;
    ULONG i;

    if (!Context)
        Context = (PTEST_CONTEXT)Items;

    _SEH2_TRY
    {
        for (i = 0; i < Needed; i++)
        {
            if (Items[i] != 1)
            {
                if (i + 1 > Size)
                    Size = i + 1;
                Result = ReadItem(Context, Items, Offset + i, &Item);
            }
            else
            {
                Result = ReadItem(Context, Items, Offset, &Item);
            }
            if (!Result)
                RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        }
    }
    _SEH2_FINALLY
    {
        if (Context->Magic == TEST_MAGIC)
            Context->Left++;
    }
    _SEH2_END;

    Items[1] = Offset + Size;
    return Result;
}

/* Variables that change in the try body, here in a loop. The handler sees the last values. */
static
DECLSPEC_NOINLINE
ULONG
KeepBuffer(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    PVOID Buffer = NULL;
    PVOID Item;
    ULONG Size = 0;
    ULONG Result = FALSE;
    ULONG i;

    if (!Context)
        Context = (PTEST_CONTEXT)Items;

    _SEH2_TRY
    {
        for (i = 0; i < Needed; i++)
        {
            if (Items[i] != 1)
            {
                if (i + 1 > Size)
                {
                    Size = i + 1;
                    if (!(Buffer = Items + 4 + i))
                    {
                        Result = FALSE;
                        break;
                    }
                }
                Result = ReadItem(Context, Items, Offset + i, &Item);
            }
            else
            {
                Result = ReadItem(Context, Items, Offset, &Item);
            }
            if (!Result)
                RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Result = FALSE;
        Offset = 0;
    }
    _SEH2_END;

    ok(Buffer == Items + 4 + Size - 1, "Buffer = %p, Items = %p, Size = %lu\n", Buffer, Items, Size);
    ok(Size == min(Context->Limit - 3 + 1, Needed), "Size = %lu\n", Size);
    if (Context->Magic == TEST_MAGIC && Offset == (Result ? 3 : 0))
        Context->Left++;
    return Result;
}

static
DECLSPEC_NOINLINE
ULONG
CatchHere(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    PVOID Item = NULL;
    ULONG Result = Offset * 32 + Needed;
    ULONG i;

    _SEH2_TRY
    {
        for (i = 0; i < Needed; i++)
        {
            if (!ReadItem(Context, Items, Offset + i, &Item))
                RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        }
    }
    _SEH2_EXCEPT(Context->Magic == TEST_MAGIC && Items[2] == TEST_MAGIC ?
                 EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        if (Context->Magic == TEST_MAGIC && Items[2] == TEST_MAGIC)
            Context->Left++;
    }
    _SEH2_END;

    Items[1] = Result + Needed;
    return Result;
}

/* A flag for the handler, as everybody writes it */
static
DECLSPEC_NOINLINE
ULONG
Locked(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    BOOLEAN Acquired = FALSE, Finished = FALSE;
    PVOID Item, Last = NULL;
    ULONG i;

    _SEH2_TRY
    {
        ReadItem(Context, Items, 0, &Item);
        Context->Entered = 0;
        Acquired = TRUE;
        for (i = 0; i < Needed; i++)
        {
            Last = Items + i;
            if (!ReadItem(Context, Items, Offset + i, &Item))
                RaiseException(TEST_EXCEPTION, 0, 0, NULL);
        }
        Finished = TRUE;
    }
    _SEH2_FINALLY
    {
        if (Acquired)
            Context->Left++;
        if (Finished)
            Context->Left += 10;
        if (Last == Items + Context->Entered - 1)
            Context->Left += 100;
    }
    _SEH2_END;

    return Offset;
}

/* The same with a fault instead of a call */
static
DECLSPEC_NOINLINE
ULONG
Fault(
    PTEST_CONTEXT Context,
    PULONG Items,
    ULONG Offset,
    ULONG Needed)
{
    volatile ULONG *Pointer = Items;
    ULONG Step = 0;
    ULONG i;

    _SEH2_TRY
    {
        for (i = 0; i < Needed; i++)
        {
            Step = i + 1;
            if (!ReadItem(Context, Items, Offset + i, (PVOID *)&Items[4]))
                Pointer = NULL;
            *Pointer = Offset;
        }
    }
    _SEH2_EXCEPT(Step == Context->Entered ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        if (Pointer == NULL && Step == Context->Entered)
            Context->Left++;
    }
    _SEH2_END;

    return Step;
}

typedef ULONG (*PTEST_FUNCTION)(PTEST_CONTEXT, PULONG, ULONG, ULONG);

static
DECLSPEC_NOINLINE
ULONG
Call(
    PTEST_FUNCTION Function,
    ULONG Limit,
    ULONG ExpectedLeft,
    int Line)
{
    TEST_CONTEXT Context = { TEST_MAGIC, 0, 0, 0 };
    ULONG Items[16] = { 0, 0, TEST_MAGIC };
    ULONG _SEH2_VOLATILE Code = 0;

    Context.Limit = Limit;

    _SEH2_TRY
    {
        Function(&Context, Items, 3, 6);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Code = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    ok_(__FILE__, Line)(Context.Magic == TEST_MAGIC, "Magic = 0x%lx\n", Context.Magic);
    ok_(__FILE__, Line)(Context.Entered == min(Limit - 3 + 1, 6), "Entered = %lu\n", Context.Entered);
    ok_(__FILE__, Line)(Context.Left == ExpectedLeft, "Left = %lu, expected %lu\n", Context.Left, ExpectedLeft);

    return Code;
}

START_TEST(seh_registers)
{
    /* With an exception in the third step, and without one */
    ok_hex(Call(LeaveByFinally, 5, 1, __LINE__), TEST_EXCEPTION);
    ok_hex(Call(LeaveByFinally, 100, 1, __LINE__), 0);
    ok_hex(Call(LeaveByTwoFinally, 5, 2, __LINE__), TEST_EXCEPTION);
    ok_hex(Call(LeaveByTwoFinally, 100, 2, __LINE__), 0);
    ok_hex(Call(LeaveInRegisters, 5, 1, __LINE__), TEST_EXCEPTION);
    ok_hex(Call(LeaveInRegisters, 100, 1, __LINE__), 0);
    ok_hex(Call(KeepBuffer, 5, 1, __LINE__), 0);
    ok_hex(Call(KeepBuffer, 100, 1, __LINE__), 0);
    ok_hex(Call(Locked, 5, 101, __LINE__), TEST_EXCEPTION);
    ok_hex(Call(Locked, 100, 111, __LINE__), 0);
    ok_hex(Call(Fault, 5, 1, __LINE__), 0);
    ok_hex(Call(Fault, 100, 0, __LINE__), 0);
    ok_hex(Call(CatchHere, 5, 1, __LINE__), 0);
    ok_hex(Call(CatchHere, 100, 0, __LINE__), 0);
}
