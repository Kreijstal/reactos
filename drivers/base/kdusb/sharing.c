#include <ntifs.h>
#include <reactos/kdnetshare.h>

/* ADAPTER SHARING ************************************************************/

/* Part of the transport contract (see kdcom.c); there is no network adapter
 * behind a DbC to share. */

NTSTATUS
NTAPI
KdNetShareRegister(_In_ PKDNET_SHARE_REGISTRATION Registration)
{
    UNREFERENCED_PARAMETER(Registration);
    return STATUS_NOT_SUPPORTED;
}

VOID
NTAPI
KdNetShareDeregister(VOID)
{
}

NTSTATUS
NTAPI
KdNetShareQuery(_Out_ PKDNET_SHARE_INFO Info)
{
    UNREFERENCED_PARAMETER(Info);
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS
NTAPI
KdNetShareTransmit(_In_reads_bytes_(Length) const UCHAR *Frame,
                   _In_ ULONG Length)
{
    UNREFERENCED_PARAMETER(Frame);
    UNREFERENCED_PARAMETER(Length);
    return STATUS_NOT_SUPPORTED;
}

ULONG
NTAPI
KdNetSharePoll(_In_ ULONG MaxFrames)
{
    UNREFERENCED_PARAMETER(MaxFrames);
    return 0;
}

NTSTATUS
NTAPI
KdNetShareRingStats(_Out_ PKDNET_SHARE_RING_STATS Stats)
{
    UNREFERENCED_PARAMETER(Stats);
    return STATUS_NOT_SUPPORTED;
}

/* EOF */
