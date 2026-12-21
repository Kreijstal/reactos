/* SPDX-License-Identifier: GPL-3.0-or-later
 * AVRCP target. Caller holds the device lock while changing registrations.
 */
#pragma once

#define AVCTP_RESPONSE                  0x02
#define AVC_RESPONSE_CHANGED            0xD
#define AVC_SUBUNIT_PANEL               0x09
#define AVRCP_VENDOR_HEADER             13
#define AVRCP_PDU_GET_CAPABILITIES      0x10
#define AVRCP_PDU_REGISTER_NOTIFICATION 0x31
#define AVRCP_CAPABILITY_EVENTS         0x03

#define AVRCP_PDU_ATTRIBUTES 0x20
#define AVRCP_PDU_PLAY_STATUS 0x30
#define AVRCP_EVENT_STATUS 1
#define AVRCP_EVENT_TRACK 2

typedef struct _AVRCP_PLAYER
{
    BTHMINI_MEDIA Media;
    ULONGLONG Track;
    /* Transaction label + 1. Zero means no outstanding registration. */
    UCHAR Pending[2];
} AVRCP_PLAYER;

static ULONG
AvrcpEvent(const AVRCP_PLAYER *Player, UCHAR Event, UCHAR *Out)
{
    ULONG Index;
    Out[0] = Event;
    if (Event == AVRCP_EVENT_STATUS)
    {
        Out[1] = Player->Media.State;
        return 2;
    }
    for (Index = 0; Index < 8; ++Index)
        Out[Index + 1] = Player->Track ? (UCHAR)(Player->Track >> (56 - Index * 8)) : 0xff;
    return 9;
}

/* Return the number of response parameters, or zero to reject the request.
 * GetElementAttributes accepts only the currently playing element (UID 0).
 * A zero attribute count requests all available attributes. */
static ULONG
AvrcpParameters(AVRCP_PLAYER *Player, UCHAR Pdu, UCHAR Label, const UCHAR *In,
                ULONG Size, UCHAR *Out, ULONG Capacity)
{
    ULONG Index, Length, Mask = 0;

    if (Capacity < 9)
        return 0;
    switch (Pdu)
    {
        case AVRCP_PDU_GET_CAPABILITIES:
            if (Size != 1)
                return 0;
            Out[0] = In[0];
            if (In[0] == 2)
            {
                Out[1] = 1;
                Out[2] = 0;
                Out[3] = 0x19;
                Out[4] = 0x58;
                return 5;
            }
            if (In[0] != AVRCP_CAPABILITY_EVENTS)
                return 0;
            Out[1] = 2;
            Out[2] = AVRCP_EVENT_STATUS;
            Out[3] = AVRCP_EVENT_TRACK;
            return 4;

        case AVRCP_PDU_PLAY_STATUS:
            if (Size)
                return 0;
            memset(Out, 0xff, 8); /* Unknown duration and position */
            Out[8] = Player->Media.State;
            return 9;

        case AVRCP_PDU_REGISTER_NOTIFICATION:
            if (Size != 5 || (In[0] != AVRCP_EVENT_STATUS && In[0] != AVRCP_EVENT_TRACK))
                return 0;
            Player->Pending[In[0] - 1] = Label + 1;
            return AvrcpEvent(Player, In[0], Out);

        case AVRCP_PDU_ATTRIBUTES:
            if (Size < 9 || Size != 9u + 4u * In[8])
                return 0;
            for (Index = 0; Index < 8; ++Index)
                if (In[Index])
                    return 0;
            if (!In[8])
                Mask = 7;
            for (Index = 9; Index < Size; Index += 4)
            {
                UCHAR Id = In[Index + 3];
                if (!In[Index] && !In[Index + 1] && !In[Index + 2] && Id >= 1 && Id <= 3)
                    Mask |= 1u << (Id - 1);
            }
            Out[0] = 0;
            Length = 1;
            for (Index = 0; Index < 3; ++Index)
            {
                UCHAR Count = Player->Media.Length[Index];
                if (!(Mask & (1u << Index)))
                    continue;
                if (Count > sizeof(Player->Media.Text[Index]) || Length + 8 + Count > Capacity)
                    return 0;
                ++Out[0];
                memset(Out + Length, 0, 8);
                Out[Length + 3] = (UCHAR)(Index + 1);
                Out[Length + 5] = 106; /* UTF-8 */
                Out[Length + 7] = Count;
                memcpy(Out + Length + 8, Player->Media.Text[Index], Count);
                Length += 8 + Count;
            }
            return Length;
        default:
            return 0;
    }
}

/* Publish at most one CHANGED response per INTERIM registration. */
static VOID
AvrcpPublish(AVRCP_PLAYER *Player, const BTHMINI_MEDIA *Media, UCHAR Response[2][AVRCP_VENDOR_HEADER + 9])
{
    ULONG Event, Index;
    BOOLEAN Changed[2];

    Changed[0] = Media->State != Player->Media.State;
    Changed[1] = FALSE;
    for (Index = 0; Index < 3; ++Index)
    {
        if (Media->Length[Index] != Player->Media.Length[Index] ||
            memcmp(Media->Text[Index], Player->Media.Text[Index], Media->Length[Index]))
            Changed[1] = TRUE;
    }
    Player->Media = *Media;
    if (Changed[1])
        ++Player->Track;
    for (Index = 0; Index < 2; ++Index)
    {
        UCHAR *Frame = Response[Index];
        if (!Changed[Index] || !Player->Pending[Index])
            continue;
        Event = Index + 1;
        Frame[0] = (UCHAR)(((Player->Pending[Index] - 1) << 4) | AVCTP_RESPONSE);
        Frame[1] = 0x11;
        Frame[2] = 0x0e;
        Frame[3] = AVC_RESPONSE_CHANGED;
        Frame[4] = AVC_SUBUNIT_PANEL << 3;
        Frame[7] = 0x19;
        Frame[8] = 0x58;
        Frame[9] = AVRCP_PDU_REGISTER_NOTIFICATION;
        Frame[12] = (UCHAR)AvrcpEvent(Player, (UCHAR)Event, Frame + AVRCP_VENDOR_HEADER);
        Player->Pending[Index] = 0;
    }
}
