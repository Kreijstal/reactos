/* SPDX-License-Identifier: GPL-2.0-or-later
 * RISC-V Supervisor Binary Interface, RV64 register convention.
 */
#include "halp.h"

#define SBI_TIME 0x54494D45
#define SBI_SRST 0x53525354
#define SBI_DBCN 0x4442434E
#define SBI_LEGACY_PUTCHAR 1

static long
HalpSbiCall(long Extension, long Function, uint64_t Arg0, uint64_t Arg1, uint64_t Arg2)
{
    register uint64_t A0 __asm__("a0") = Arg0;
    register uint64_t A1 __asm__("a1") = Arg1;
    register uint64_t A2 __asm__("a2") = Arg2;
    register long A6 __asm__("a6") = Function;
    register long A7 __asm__("a7") = Extension;

    __asm__ volatile ("ecall" : "+r"(A0), "+r"(A1) : "r"(A2), "r"(A6), "r"(A7) : "memory");
    return (long)A0;
}

long
HalpSetTimer(uint64_t Deadline)
{
    return HalpSbiCall(SBI_TIME, 0, Deadline, 0, 0);
}

static void
HalpPutChar(char Character)
{
    /* DBCN console_write_byte takes a value, so it also works after paging. */
    if (HalpSbiCall(SBI_DBCN, 2, Character, 0, 0) != 0)
        HalpSbiCall(SBI_LEGACY_PUTCHAR, 0, Character, 0, 0);
}

void
HalpPrint(const char *Text)
{
    while (*Text)
        HalpPutChar(*Text++);
}

void
HalpPrintNumber(uint64_t Value)
{
    char Digits[20];
    size_t Count = 0;

    do
    {
        Digits[Count++] = '0' + Value % 10;
        Value /= 10;
    } while (Value);
    while (Count)
        HalpPutChar(Digits[--Count]);
}

_Noreturn void
HalpStop(const char *Failure)
{
    __asm__ volatile ("csrw sie, zero" ::: "memory");
    if (Failure)
    {
        HalpPrint("RV64 FAIL ");
        HalpPrint(Failure);
        HalpPrint("\n");
    }
    HalpSbiCall(SBI_SRST, 0, 0, Failure != NULL, 0);
    for (;;)
        __asm__ volatile ("wfi");
}

long
HalpStartHart(uint64_t Hart, uintptr_t Entry, uint64_t Opaque)
{
    return HalpSbiCall(0x48534D, 0, Hart, Entry, Opaque);
}

long
HalpSendIpi(uint64_t HartMask)
{
    return HalpSbiCall(0x735049, 0, HartMask, 0, 0);
}
