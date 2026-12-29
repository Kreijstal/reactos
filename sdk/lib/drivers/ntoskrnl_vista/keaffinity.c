/*
 * PROJECT:     ReactOS Kernel - Vista+ APIs
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     System affinity functions of Vista+
 *
 * They are in a file of their own because the kernel has its own versions and
 * links this library as well.
 */

#include <ntdef.h>
#include <ntifs.h>

/* Returns 0, the value for a thread that was running with its user affinity */
_IRQL_requires_min_(PASSIVE_LEVEL)
_IRQL_requires_max_(APC_LEVEL)
NTKRNLVISTAAPI
KAFFINITY
NTAPI
KeSetSystemAffinityThreadEx(
    _In_ KAFFINITY Affinity)
{
    KeSetSystemAffinityThread(Affinity);
    return 0;
}

_IRQL_requires_min_(PASSIVE_LEVEL)
_IRQL_requires_max_(APC_LEVEL)
NTKRNLVISTAAPI
VOID
NTAPI
KeRevertToUserAffinityThreadEx(
    _In_ KAFFINITY Affinity)
{
    if (Affinity == 0)
        KeRevertToUserAffinityThread();
    else
        KeSetSystemAffinityThread(Affinity);
}
