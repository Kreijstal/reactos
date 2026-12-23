/*
 * PROJECT:     ReactOS USB EHCI Miniport Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Access to the memory mapped configuration space of AMD processors
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

/* The processor only supports these accesses with eax as the other operand
 * (BKDG for family 15h models 10h-1Fh, 2.7.1), which a compiler does not
 * guarantee. */

#include <asm.inc>

.code

#ifdef _M_AMD64

/* ULONG EhciAmdReadConfig(volatile ULONG *Address) */
PUBLIC EhciAmdReadConfig
EhciAmdReadConfig:
    mov eax, dword ptr [rcx]
    ret

/* VOID EhciAmdWriteConfig(volatile ULONG *Address, ULONG Value) */
PUBLIC EhciAmdWriteConfig
EhciAmdWriteConfig:
    mov eax, edx
    mov dword ptr [rcx], eax
    ret

#else

/* ULONG __cdecl EhciAmdReadConfig(volatile ULONG *Address) */
PUBLIC _EhciAmdReadConfig
_EhciAmdReadConfig:
    mov ecx, dword ptr [esp + 4]
    mov eax, dword ptr [ecx]
    ret

/* VOID __cdecl EhciAmdWriteConfig(volatile ULONG *Address, ULONG Value) */
PUBLIC _EhciAmdWriteConfig
_EhciAmdWriteConfig:
    mov ecx, dword ptr [esp + 4]
    mov eax, dword ptr [esp + 8]
    mov dword ptr [ecx], eax
    ret

#endif

END
