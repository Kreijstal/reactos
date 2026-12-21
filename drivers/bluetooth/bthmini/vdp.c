/* SPDX-License-Identifier: GPL-3.0-or-later
 * Outgoing Bluetooth Video Distribution Profile source, H.263 baseline.
 * Only the radio worker accesses this state, including file cleanup.
 */
#include <ntifs.h>
#include "bthmini.h"

#define VDP_PSM 0x0019
#define VDP_SEID (1 << 2)
#define VDP_DISCOVER 1
#define VDP_CAPABILITIES 2
#define VDP_CONFIGURE 3
#define VDP_OPEN 6
#define VDP_START 7
#define VDP_CLOSE 8
#define VDP_ABORT 10
#define VDP_ALL_CAPABILITIES 12

typedef struct _BTHMINI_VIDEO
{
    WDFFILEOBJECT Owner;
    PBTHMINI_REMOTE Peer;
    PBTHMINI_CHANNEL Signal, Media;
    BOOLEAN Querying, Running, Closing, Drain;
    NTSTATUS Status;
    ULONGLONG Deadline, ReportUntil;
    UCHAR Label, Pending, Endpoint, Candidates[62], Count;
    ULONG Ssrc, Origin, Record;
    USHORT Sequence;
    UCHAR Remaining;
    USHORT Used;
    UCHAR Message[1024];
} VIDEO;

static const BTHMINI_CHANNEL_CALLBACKS VdpCallbacks;
/* Media transport, then media codec (video, H.263 baseline, level 10). */
static const UCHAR VdpCaps[] = {1, 0, 7, 3, 0x10, 0, 0x80};

/* Video Source 0x1303, L2CAP PSM 25, AVDTP 1.3, public browse
 * group and Video Distribution 1.1. Publish only during projection. */
static const UCHAR VdpRecord[] =
{
    0x35, 0x32,
    0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x13, 0x03,
    0x09, 0x00, 0x04, 0x35, 0x10,
    0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x19,
    0x35, 0x06, 0x19, 0x00, 0x19, 0x09, 0x01, 0x03,
    0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10, 0x02,
    0x09, 0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x13, 0x05, 0x09, 0x01, 0x01
};
C_ASSERT(sizeof(VdpRecord) == 2 + 0x32);

static ULONGLONG VdpNow(VOID)
{
    return KeQueryInterruptTime() / 10000;
}

/* Disconnect from the worker tick, never while L2CAP is traversing its
 * channel list. A link loss can report both channels in the same pass. */
static VOID VdpFinish(VIDEO *Video, NTSTATUS Status)
{
    Video->Running = FALSE;
    Video->Drain = TRUE;
    if (NT_SUCCESS(Video->Status) && !NT_SUCCESS(Status))
    {
        Video->Status = Status;
        /* Preserve the cause across the asynchronous close for the
         * application's next status request. */
        Video->ReportUntil = VdpNow() + 1500;
    }
}

static VOID VdpCommand(PBTHMINI_DEVICE Dev, VIDEO *Video, UCHAR Command)
{
    UCHAR Message[4 + sizeof(VdpCaps)];
    ULONG Size = 2;
    NTSTATUS Status;

    Video->Label = (Video->Label + 1) & 15;
    Video->Pending = Command;
    Video->Deadline = VdpNow() + (Command == VDP_CLOSE ? 2000 : 8000);
    Message[0] = Video->Label << 4;
    Message[1] = Command;
    if (Command != VDP_DISCOVER)
        Message[Size++] = Video->Endpoint;
    if (Command == VDP_CONFIGURE)
    {
        Message[Size++] = VDP_SEID;
        RtlCopyMemory(Message + Size, VdpCaps, sizeof(VdpCaps));
        Size += sizeof(VdpCaps);
    }
    Status = BthL2capSend(Dev, Video->Signal, Message, Size);
    if (!NT_SUCCESS(Status))
        VdpFinish(Video, Status);
}

static VOID VdpNext(PBTHMINI_DEVICE Dev, VIDEO *Video)
{
    if (!Video->Count)
    {
        VdpFinish(Video, STATUS_NOT_SUPPORTED);
        return;
    }
    Video->Endpoint = Video->Candidates[--Video->Count];
    VdpCommand(Dev, Video, VDP_CAPABILITIES);
}

static BOOLEAN VdpSupported(const UCHAR *Data, ULONG Length)
{
    BOOLEAN Transport = FALSE, H263 = FALSE;
    while (Length >= 2)
    {
        UCHAR Size = Data[1];
        if (Size > Length - 2)
            return FALSE;
        if (Data[0] == 1 && !Size)
            Transport = TRUE;
        if (Data[0] == 7 && Size == 3 && Data[2] == 0x10 && !Data[3] && (Data[4] & 0x80))
            H263 = TRUE;
        Data += 2 + Size;
        Length -= 2 + Size;
    }
    return !Length && Transport && H263;
}

static VOID VdpRespond(PBTHMINI_DEVICE Dev, VIDEO *Video, const UCHAR *Data, ULONG Length)
{
    UCHAR Reply[2 + sizeof(VdpCaps)] = {(Data[0] & 0xf0) | 2, Data[1]};
    ULONG Size = 2;

    if (Data[1] == VDP_DISCOVER && Length == 2)
    {
        Reply[Size++] = VDP_SEID | (Video->Media ? 2 : 0);
        Reply[Size++] = 0x10; /* Video source */
    }
    else if ((Data[1] == VDP_CAPABILITIES || Data[1] == VDP_ALL_CAPABILITIES) &&
             Length == 3 && Data[2] == VDP_SEID)
    {
        RtlCopyMemory(Reply + Size, VdpCaps, sizeof(VdpCaps));
        Size += sizeof(VdpCaps);
    }
    else if ((Data[1] == VDP_CLOSE || Data[1] == VDP_ABORT) && Length == 3 && Data[2] == VDP_SEID)
        VdpFinish(Video, STATUS_CONNECTION_DISCONNECTED);
    else
    {
        Reply[0] |= 1; /* Reject */
        Reply[Size++] = 0x19; /* NOT_SUPPORTED_COMMAND */
    }
    BthL2capSend(Dev, Video->Signal, Reply, Size);
}

static VOID VdpReceive(PBTHMINI_DEVICE Dev, PBTHMINI_CHANNEL Channel, const UCHAR *Data, ULONG Length)
{
    VIDEO *Video = Channel->Context;
    UCHAR Command;
    NTSTATUS Status;
    ULONG i;

    if (Channel != Video->Signal || Video->Drain)
        return;
    if (Length < 2)
        goto Invalid;
    /* AVDTP Start carries the total packet count. Continuation and End
     * carry only the label and message type, without the signal ID. */
    if (Video->Remaining)
    {
        if ((Data[0] & 0xf3) != Video->Message[0] ||
            (Data[0] & 0x0c) != (Video->Remaining == 1 ? 12 : 8) ||
            Length - 1 > sizeof(Video->Message) - Video->Used)
            goto Invalid;
        RtlCopyMemory(Video->Message + Video->Used, Data + 1, Length - 1);
        Video->Used += (USHORT)(Length - 1);
        if (--Video->Remaining)
            return;
        Data = Video->Message;
        Length = Video->Used;
    }
    else if (Data[0] & 0x0c)
    {
        if ((Data[0] & 0x0c) != 4 || Length < 3 || Data[1] < 2 ||
            Length - 1 > sizeof(Video->Message))
            goto Invalid;
        Video->Message[0] = Data[0] & 0xf3;
        Video->Remaining = Data[1] - 1;
        Video->Used = (USHORT)(Length - 1);
        RtlCopyMemory(Video->Message + 1, Data + 2, Length - 2);
        return;
    }
    if (!(Data[0] & 3))
    {
        VdpRespond(Dev, Video, Data, Length);
        return;
    }
    if (!Video->Pending || (Data[0] >> 4) != Video->Label || Data[1] != Video->Pending)
        return;
    Command = Video->Pending;
    Video->Pending = 0;
    if ((Data[0] & 3) != 2)
    {
        if (Command == VDP_CAPABILITIES)
            VdpNext(Dev, Video);
        else
            VdpFinish(Video, STATUS_CONNECTION_REFUSED);
        return;
    }
    switch (Command)
    {
        case VDP_DISCOVER:
            if (Length & 1)
                goto Invalid;
            for (i = 2; i + 1 < Length && Video->Count < sizeof(Video->Candidates); i += 2)
            {
                if (Data[i+1] == 0x18 && !(Data[i] & 3) && Data[i] && Data[i] < 0xfc)
                    Video->Candidates[Video->Count++] = Data[i];
            }
            VdpNext(Dev, Video);
            break;
        case VDP_CAPABILITIES:
            if (VdpSupported(Data + 2, Length - 2))
                VdpCommand(Dev, Video, VDP_CONFIGURE);
            else
                VdpNext(Dev, Video);
            break;
        case VDP_CONFIGURE:
            VdpCommand(Dev, Video, VDP_OPEN);
            break;
        case VDP_OPEN:
            Video->Deadline = VdpNow() + 15000;
            Status = BthL2capConnect(Dev, Video->Peer, VDP_PSM, &VdpCallbacks, Video, &Video->Media);
            if (!NT_SUCCESS(Status))
                VdpFinish(Video, Status);
            break;
        case VDP_START:
            Video->Running = TRUE;
            Video->Deadline = VdpNow() + 10000;
            break;
        case VDP_CLOSE:
            VdpFinish(Video, STATUS_SUCCESS);
            break;
    }
    return;
Invalid:
    VdpFinish(Video, STATUS_DEVICE_PROTOCOL_ERROR);
}

static VOID VdpClosed(PBTHMINI_DEVICE Dev, PBTHMINI_CHANNEL Channel, NTSTATUS Status)
{
    VIDEO *Video = Channel->Context;
    UNREFERENCED_PARAMETER(Dev);
    if (Channel == Video->Signal)
        Video->Signal = NULL;
    else if (Channel == Video->Media)
        Video->Media = NULL;
    VdpFinish(Video, NT_SUCCESS(Status) ? STATUS_CONNECTION_DISCONNECTED : Status);
}

static VOID VdpOpened(PBTHMINI_DEVICE Dev, PBTHMINI_CHANNEL Channel, NTSTATUS Status)
{
    VIDEO *Video = Channel->Context;
    if (!NT_SUCCESS(Status))
        VdpClosed(Dev, Channel, Status);
    else if (!Video->Drain)
        VdpCommand(Dev, Video, Channel == Video->Signal ? VDP_DISCOVER : VDP_START);
}

static const BTHMINI_CHANNEL_CALLBACKS VdpCallbacks = {VdpOpened, VdpReceive, VdpClosed};

static VOID VdpService(PBTHMINI_DEVICE Dev, PBTHMINI_REMOTE Remote, PVOID Context, NTSTATUS Status,
                       const UCHAR *Records, ULONG Length)
{
    VIDEO *Video = Context;
    ULONG Offset = 0, Size;
    const UCHAR *Record;
    PLIST_ENTRY Entry;
    Video->Querying = FALSE;
    if (Video->Drain || Dev->Stopping)
        return;
    if (!NT_SUCCESS(Status) || !BthSdpNextRecord(Records, Length, &Offset, &Record, &Size) || Size <= 2)
    {
        VdpFinish(Video, NT_SUCCESS(Status) ? STATUS_NOT_FOUND : Status);
        return;
    }
    /* AVDTP uses one signaling channel per peer. Never send video on
     * an audio profile's transport or open a second signaling session. */
    for (Entry = Dev->Channels.Flink; Entry != &Dev->Channels; Entry = Entry->Flink)
    {
        PBTHMINI_CHANNEL Other = CONTAINING_RECORD(Entry, BTHMINI_CHANNEL, Link);
        if (Other->Remote == Remote && Other->Psm == VDP_PSM)
        {
            VdpFinish(Video, STATUS_DEVICE_BUSY);
            return;
        }
    }
    Video->Deadline = VdpNow() + 15000;
    Status = BthL2capConnect(Dev, Remote, VDP_PSM, &VdpCallbacks, Video, &Video->Signal);
    if (!NT_SUCCESS(Status))
        VdpFinish(Video, Status);
}

static VOID VdpStop(PBTHMINI_DEVICE Dev, VIDEO *Video)
{
    Video->Owner = NULL;
    if (Video->Running)
    {
        Video->Running = FALSE;
        Video->Closing = TRUE;
        VdpCommand(Dev, Video, VDP_CLOSE);
    }
    else if (!Video->Closing)
        VdpFinish(Video, STATUS_CANCELLED);
}

VOID BthVideoFileClosed(PBTHMINI_DEVICE Dev, WDFFILEOBJECT FileObject)
{
    VIDEO *Video = Dev->Video;
    if (Video && Video->Owner == FileObject)
        VdpStop(Dev, Video);
}

VOID BthVideoTick(PBTHMINI_DEVICE Dev)
{
    VIDEO *Video = Dev->Video;
    if (!Video)
        return;
    if (Dev->Stopping || VdpNow() >= Video->Deadline)
        VdpFinish(Video, STATUS_IO_TIMEOUT);
    if (!Video->Drain)
        return;
    if (Video->Record)
    {
        BthSdpRemoveRecord(Dev, Video->Record);
        Video->Record = 0;
    }
    if (Video->Media)
        BthL2capDisconnect(Dev, Video->Media);
    if (Video->Signal)
        BthL2capDisconnect(Dev, Video->Signal);
    if (!Video->Querying && !Video->Media && !Video->Signal &&
        (Dev->Stopping || !Video->Owner || VdpNow() >= Video->ReportUntil))
    {
        Dev->Video = NULL;
        ExFreePoolWithTag(Video, BTHMINI_TAG);
    }
}

/* RFC 2429. Omit the two zero bytes of the picture start code only in
 * the first packet. The RTP marker denotes the last fragment. */
static NTSTATUS VdpPicture(PBTHMINI_DEVICE Dev, VIDEO *Video, const UCHAR *Data, ULONG Length, ULONG Clock)
{
    UCHAR Packet[672] = {0x80};
    ULONG Offset = 2, Mtu, Time = Video->Origin + Clock;
    if (!Video->Running || !Video->Media || !Video->Peer->Encrypted)
        return STATUS_DEVICE_NOT_READY;
    if (Length < 7 || Length > BTH_VIDEO_MAX_FRAME || Data[0] || Data[1] || (Data[2] & 0xfc) != 0x80)
        return STATUS_INVALID_PARAMETER;
    Mtu = min(Video->Media->RemoteMtu, sizeof(Packet));
    if (Mtu < 48)
        return STATUS_INVALID_BUFFER_SIZE;
    Packet[4] = (UCHAR)(Time >> 24);
    Packet[5] = (UCHAR)(Time >> 16);
    Packet[6] = (UCHAR)(Time >> 8);
    Packet[7] = (UCHAR)Time;
    RtlCopyMemory(Packet + 8, &Video->Ssrc, 4);
    while (Offset < Length)
    {
        ULONG Chunk = min(Length - Offset, Mtu - 14);
        NTSTATUS Status;
        Packet[1] = 96 | (Offset + Chunk == Length ? 0x80 : 0);
        Packet[2] = (UCHAR)(Video->Sequence >> 8);
        Packet[3] = (UCHAR)Video->Sequence++;
        Packet[12] = Offset == 2 ? 4 : 0;
        RtlCopyMemory(Packet + 14, Data + Offset, Chunk);
        Status = BthL2capSend(Dev, Video->Media, Packet, 14 + Chunk);
        if (!NT_SUCCESS(Status))
            return Status;
        Offset += Chunk;
    }
    Video->Deadline = VdpNow() + 10000;
    return STATUS_SUCCESS;
}

NTSTATUS BthVideoControl(PBTHMINI_DEVICE Dev, WDFREQUEST Request, PULONG_PTR Information)
{
    const ULONG Header = FIELD_OFFSET(BTHMINI_VIDEO_REQUEST, Picture);
    WDFFILEOBJECT File = WdfRequestGetFileObject(Request);
    PBTHMINI_VIDEO_REQUEST Input;
    VIDEO *Video = Dev->Video;
    PBTHMINI_REMOTE Peer;
    size_t Length;
    PULONG Ready;
    ULONG Seed;
    NTSTATUS Status;

    Status = WdfRequestRetrieveInputBuffer(Request, Header, (PVOID *)&Input, &Length);
    if (!NT_SUCCESS(Status) || !File || Length > Header + BTH_VIDEO_MAX_FRAME)
        return STATUS_INVALID_PARAMETER;
    if (Input->Operation == BTH_VIDEO_START)
    {
        if (Video)
            return STATUS_DEVICE_BUSY;
        Peer = BthRadioFindRemote(Dev, Input->Address);
        if (!Peer || !(Peer->Flags & BDIF_PAIRED) || !Peer->HasLinkKey)
            return STATUS_DEVICE_NOT_CONNECTED;
        Video = ExAllocatePoolZero(NonPagedPool, sizeof(*Video), BTHMINI_TAG);
        if (!Video)
            return STATUS_INSUFFICIENT_RESOURCES;
        Seed = KeQueryPerformanceCounter(NULL).LowPart ^ (ULONG)Peer->Address;
        Video->Ssrc = RtlRandomEx(&Seed);
        Video->Origin = RtlRandomEx(&Seed);
        Video->Sequence = (USHORT)RtlRandomEx(&Seed);
        Video->Peer = Peer;
        Video->Owner = File;
        Video->Deadline = VdpNow() + 30000;
        Status = BthSdpAddRecord(Dev, VdpRecord, sizeof(VdpRecord), NULL, &Video->Record);
        if (NT_SUCCESS(Status))
        {
            Video->Querying = TRUE;
            Status = BthSdpQueryRecords(Dev, Peer, VideoSinkServiceClassID_UUID16, VdpService, Video);
        }
        if (!NT_SUCCESS(Status))
        {
            if (Video->Record)
                BthSdpRemoveRecord(Dev, Video->Record);
            ExFreePoolWithTag(Video, BTHMINI_TAG);
            return Status;
        }
        Dev->Video = Video;
        return STATUS_SUCCESS;
    }
    if (!Video || Video->Owner != File || Video->Peer->Address != Input->Address)
        return STATUS_INVALID_HANDLE;
    if (Input->Operation == BTH_VIDEO_STOP)
    {
        VdpStop(Dev, Video);
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Video->Status))
        return Video->Status;
    if (Input->Operation == BTH_VIDEO_FRAME)
        return VdpPicture(Dev, Video, Input->Picture, (ULONG)Length - Header, Input->Clock90k);
    if (Input->Operation != BTH_VIDEO_STATUS)
        return STATUS_INVALID_PARAMETER;
    Status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*Ready), (PVOID *)&Ready, NULL);
    if (NT_SUCCESS(Status))
    {
        *Ready = Video->Running;
        *Information = sizeof(*Ready);
    }
    return Status;
}
