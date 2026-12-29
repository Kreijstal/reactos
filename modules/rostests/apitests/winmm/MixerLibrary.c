/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the mixer library behind wdmaud with a filter it cannot read
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmixer.h>

static ULONG TopologyQueries;

static PVOID Alloc(ULONG NumberOfBytes)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, NumberOfBytes);
}

static VOID Free(PVOID Block)
{
    /* A later use of the block shows */
    FillMemory(Block, HeapSize(GetProcessHeap(), 0, Block), 0xDD);
    HeapFree(GetProcessHeap(), 0, Block);
}

static VOID Copy(PVOID Dst, PVOID Src, ULONG Length)
{
    CopyMemory(Dst, Src, Length);
}

/* A filter that has pins but fails every topology query */
static MIXER_STATUS Control(HANDLE hMixer, ULONG IoControlCode, PVOID InBuffer, ULONG InBufferSize,
                            PVOID OutBuffer, ULONG OutBufferSize, PULONG BytesReturned)
{
    PKSPROPERTY Property = InBuffer;

    *BytesReturned = 0;
    if (IoControlCode != IOCTL_KS_PROPERTY || InBufferSize < sizeof(KSPROPERTY))
        return MM_STATUS_UNSUCCESSFUL;

    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Pin) && Property->Id == KSPROPERTY_PIN_CTYPES &&
        OutBufferSize >= sizeof(ULONG))
    {
        *(PULONG)OutBuffer = 2;
        *BytesReturned = sizeof(ULONG);
        return MM_STATUS_SUCCESS;
    }
    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Topology))
        TopologyQueries++;
    return MM_STATUS_UNSUCCESSFUL;
}

/* A filter with a render path (pin 0 -> DAC -> pin 1 -> sum -> pin 4) and a capture path (pin 2 -> ADC -> pin 3)
 * whose capture pin has no data ranges */
static MIXER_STATUS ReturnItems(const void *Items, ULONG Count, ULONG Size, PVOID OutBuffer, ULONG OutBufferSize,
                                PULONG BytesReturned)
{
    PKSMULTIPLE_ITEM MultipleItem = OutBuffer;

    *BytesReturned = sizeof(*MultipleItem) + Count * Size;
    if (OutBufferSize < *BytesReturned)
        return MM_STATUS_MORE_ENTRIES;
    MultipleItem->Size = *BytesReturned;
    MultipleItem->Count = Count;
    CopyMemory(MultipleItem + 1, Items, Count * Size);
    return MM_STATUS_SUCCESS;
}

static const KSTOPOLOGY_CONNECTION NoCaptureConnections[] =
{
    { KSFILTER_NODE, 0, 0, 1 },
    { 0, 0, KSFILTER_NODE, 1 },
    { KSFILTER_NODE, 2, 1, 1 },
    { 1, 0, KSFILTER_NODE, 3 },
    { KSFILTER_NODE, 1, 2, 1 },
    { 2, 0, KSFILTER_NODE, 4 },
};

/* A filter like the one of a USB headset: pin 0 -> SRC -> mute -> volume -> DAC -> pin 1, and nothing after that */
static const KSTOPOLOGY_CONNECTION OnePathConnections[] =
{
    { KSFILTER_NODE, 0, 0, 1 },
    { 0, 0, 1, 1 },
    { 1, 0, 2, 1 },
    { 2, 0, 3, 1 },
    { 3, 0, KSFILTER_NODE, 1 },
};

static const GUID SrcNode = { STATIC_KSNODETYPE_SRC };

static BOOL OnePath;

static MIXER_STATUS ControlRender(HANDLE hMixer, ULONG IoControlCode, PVOID InBuffer, ULONG InBufferSize,
                                  PVOID OutBuffer, ULONG OutBufferSize, PULONG BytesReturned)
{
    PKSPROPERTY Property = InBuffer;
    KSDATARANGE_AUDIO Range;
    GUID Nodes[4];

    *BytesReturned = 0;
    if (IoControlCode != IOCTL_KS_PROPERTY || InBufferSize < sizeof(KSPROPERTY))
        return MM_STATUS_UNSUCCESSFUL;

    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Topology))
    {
        if (Property->Id == KSPROPERTY_TOPOLOGY_NODES)
        {
            if (OnePath)
            {
                Nodes[0] = SrcNode;
                Nodes[1] = KSNODETYPE_MUTE;
                Nodes[2] = KSNODETYPE_VOLUME;
                Nodes[3] = KSNODETYPE_DAC;
                return ReturnItems(Nodes, 4, sizeof(GUID), OutBuffer, OutBufferSize, BytesReturned);
            }
            Nodes[0] = KSNODETYPE_DAC;
            Nodes[1] = KSNODETYPE_ADC;
            Nodes[2] = KSNODETYPE_SUM;
            return ReturnItems(Nodes, 3, sizeof(GUID), OutBuffer, OutBufferSize, BytesReturned);
        }
        if (Property->Id == KSPROPERTY_TOPOLOGY_CONNECTIONS)
        {
            if (OnePath)
                return ReturnItems(OnePathConnections, ARRAYSIZE(OnePathConnections), sizeof(KSTOPOLOGY_CONNECTION),
                                   OutBuffer, OutBufferSize, BytesReturned);
            return ReturnItems(NoCaptureConnections, ARRAYSIZE(NoCaptureConnections), sizeof(KSTOPOLOGY_CONNECTION),
                               OutBuffer, OutBufferSize, BytesReturned);
        }
    }
    else if (IsEqualGUID(&Property->Set, &KSPROPSETID_Pin))
    {
        if (Property->Id == KSPROPERTY_PIN_CTYPES && OutBufferSize >= sizeof(ULONG))
        {
            *(PULONG)OutBuffer = OnePath ? 2 : 5;
            *BytesReturned = sizeof(ULONG);
            return MM_STATUS_SUCCESS;
        }
        if (Property->Id == KSPROPERTY_PIN_DATARANGES && ((PKSP_PIN)InBuffer)->PinId == 0)
        {
            ZeroMemory(&Range, sizeof(Range));
            Range.DataRange.FormatSize = sizeof(Range);
            Range.DataRange.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
            Range.DataRange.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
            Range.DataRange.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
            Range.MaximumChannels = 2;
            Range.MinimumBitsPerSample = Range.MaximumBitsPerSample = 16;
            Range.MinimumSampleFrequency = Range.MaximumSampleFrequency = 48000;
            return ReturnItems(&Range, 1, sizeof(Range), OutBuffer, OutBufferSize, BytesReturned);
        }
    }
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS Open(LPWSTR DevicePath, PHANDLE hDevice)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS Close(HANDLE hDevice)
{
    return MM_STATUS_SUCCESS;
}

static MIXER_STATUS OpenKey(HANDLE hKey, LPWSTR SubKey, ULONG DesiredAccess, PHANDLE OutKey)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS QueryKeyValue(HANDLE hKey, LPWSTR KeyName, PVOID *ResultBuffer, PULONG ResultLength, PULONG KeyType)
{
    return MM_STATUS_UNSUCCESSFUL;
}

static MIXER_STATUS CloseKey(HANDLE hKey)
{
    return MM_STATUS_SUCCESS;
}

static PVOID AllocEventData(ULONG ExtraBytes)
{
    return Alloc(ExtraBytes + 64);
}

static VOID FreeEventData(PVOID EventData)
{
    Free(EventData);
}

static WCHAR DeviceName[] = L"\\\\?\\unreadable_filter";

static MIXER_STATUS Enum(PVOID EnumContext, ULONG DeviceIndex, LPWSTR *Name, PHANDLE OutHandle, PHANDLE OutKey)
{
    if (DeviceIndex > 0)
        return MM_STATUS_NO_MORE_DEVICES;
    *Name = DeviceName;
    *OutHandle = (HANDLE)(ULONG_PTR)0x1234;
    *OutKey = NULL;
    return MM_STATUS_SUCCESS;
}

/* Sound cards of several filters: a wave filter plays into pin 0 -> DAC -> pin 1 and records from
 * pin 2 -> ADC -> pin 3. A topology filter connects pin 0 -> volume -> pin 1, and pin 2 -> volume -> pin 3 */
typedef struct
{
    PCWSTR Name;
    const GUID *Nodes[2];
    ULONG PinCount;
    ULONG ConnectionCount;
    KSTOPOLOGY_CONNECTION Connections[4];
    struct
    {
        PCWSTR Name;
        ULONG Pin;
    } Links[4];
} TEST_FILTER;

#define WAVE L"\\\\?\\wave"
#define WAVE2 L"\\\\?\\wave2"
#define TOPOLOGY L"\\\\?\\topology"
#define NODES_WAVE { &KSNODETYPE_DAC, &KSNODETYPE_ADC }
#define NODES_TOPOLOGY { &KSNODETYPE_VOLUME, &KSNODETYPE_VOLUME }
#define BOTH_PATHS 4, 4, { { KSFILTER_NODE, 0, 0, 1 }, { 0, 0, KSFILTER_NODE, 1 }, { KSFILTER_NODE, 2, 1, 1 }, { 1, 0, KSFILTER_NODE, 3 } }

typedef struct
{
    PCSTR Name;
    ULONG Mixers, WaveOut, WaveIn;
    TEST_FILTER Filters[3];
} TEST_CARD;

static const TEST_CARD Cards[] =
{
    {
        "Normal", 1, 1, 1,
        {
            { WAVE, NODES_WAVE, BOTH_PATHS, { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
    {
        "Playback leads to an unknown filter", 1, 1, 1,
        {
            { WAVE, NODES_WAVE, BOTH_PATHS, { { 0 }, { L"\\\\?\\nowhere", 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
    {
        "Playback leads to an unknown pin", 1, 1, 1,
        {
            { WAVE, NODES_WAVE, BOTH_PATHS, { { 0 }, { TOPOLOGY, 77 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
    {
        "Two wave filters share a topology filter", 2, 2, 2,
        {
            { WAVE, NODES_WAVE, BOTH_PATHS, { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { WAVE2, NODES_WAVE, BOTH_PATHS, { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
    {
        "Playback ends in the topology filter", 1, 1, 1,
        {
            { WAVE, NODES_WAVE, BOTH_PATHS, { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, 4, 3, { { KSFILTER_NODE, 0, 0, 1 }, { KSFILTER_NODE, 2, 1, 1 }, { 1, 0, KSFILTER_NODE, 3 } } },
        }
    },
    {
        "Nothing leads to the DAC", 1, 0, 1,
        {
            { WAVE, NODES_WAVE, 4, 3, { { 0, 0, KSFILTER_NODE, 1 }, { KSFILTER_NODE, 2, 1, 1 }, { 1, 0, KSFILTER_NODE, 3 } },
              { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
    {
        "Nothing comes out of the DAC", 1, 1, 1,
        {
            { WAVE, NODES_WAVE, 4, 3, { { KSFILTER_NODE, 0, 0, 1 }, { KSFILTER_NODE, 2, 1, 1 }, { 1, 0, KSFILTER_NODE, 3 } },
              { { 0 }, { TOPOLOGY, 0 }, { TOPOLOGY, 3 }, { 0 } } },
            { TOPOLOGY, NODES_TOPOLOGY, BOTH_PATHS },
        }
    },
};

static const TEST_CARD *Card;

static MIXER_STATUS EnumCard(PVOID EnumContext, ULONG DeviceIndex, LPWSTR *Name, PHANDLE OutHandle, PHANDLE OutKey)
{
    if (DeviceIndex >= ARRAYSIZE(Card->Filters) || !Card->Filters[DeviceIndex].Name)
        return MM_STATUS_NO_MORE_DEVICES;
    *Name = (LPWSTR)Card->Filters[DeviceIndex].Name;
    *OutHandle = (HANDLE)(ULONG_PTR)(DeviceIndex + 1);
    *OutKey = NULL;
    return MM_STATUS_SUCCESS;
}

static MIXER_STATUS ControlCard(HANDLE hMixer, ULONG IoControlCode, PVOID InBuffer, ULONG InBufferSize,
                                PVOID OutBuffer, ULONG OutBufferSize, PULONG BytesReturned)
{
    const TEST_FILTER *Filter = &Card->Filters[(ULONG_PTR)hMixer - 1];
    PKSPROPERTY Property = InBuffer;
    ULONG PinId;
    GUID Nodes[2];

    *BytesReturned = 0;
    if (IoControlCode != IOCTL_KS_PROPERTY || InBufferSize < sizeof(KSPROPERTY))
        return MM_STATUS_UNSUCCESSFUL;

    if (IsEqualGUID(&Property->Set, &KSPROPSETID_Topology))
    {
        if (Property->Id == KSPROPERTY_TOPOLOGY_NODES)
        {
            Nodes[0] = *Filter->Nodes[0];
            Nodes[1] = *Filter->Nodes[1];
            return ReturnItems(Nodes, 2, sizeof(GUID), OutBuffer, OutBufferSize, BytesReturned);
        }
        if (Property->Id == KSPROPERTY_TOPOLOGY_CONNECTIONS)
            return ReturnItems(Filter->Connections, Filter->ConnectionCount, sizeof(KSTOPOLOGY_CONNECTION),
                               OutBuffer, OutBufferSize, BytesReturned);
        return MM_STATUS_UNSUCCESSFUL;
    }
    if (!IsEqualGUID(&Property->Set, &KSPROPSETID_Pin))
        return MM_STATUS_UNSUCCESSFUL;

    if (Property->Id == KSPROPERTY_PIN_CTYPES && OutBufferSize >= sizeof(ULONG))
    {
        *(PULONG)OutBuffer = Filter->PinCount;
        *BytesReturned = sizeof(ULONG);
        return MM_STATUS_SUCCESS;
    }
    if (InBufferSize < sizeof(KSP_PIN))
        return MM_STATUS_UNSUCCESSFUL;
    PinId = ((PKSP_PIN)InBuffer)->PinId;
    if (Property->Id == KSPROPERTY_PIN_DATARANGES && Filter->Nodes[0] == &KSNODETYPE_DAC && (PinId == 0 || PinId == 3))
    {
        KSP_PIN Pin = *(PKSP_PIN)InBuffer;

        Pin.PinId = 0;
        return ControlRender(hMixer, IoControlCode, &Pin, sizeof(Pin), OutBuffer, OutBufferSize, BytesReturned);
    }
    if (Property->Id == KSPROPERTY_PIN_PHYSICALCONNECTION && PinId < ARRAYSIZE(Filter->Links) && Filter->Links[PinId].Name)
    {
        PKSPIN_PHYSICALCONNECTION Connection = OutBuffer;
        ULONG Length = (lstrlenW(Filter->Links[PinId].Name) + 1) * sizeof(WCHAR);

        *BytesReturned = FIELD_OFFSET(KSPIN_PHYSICALCONNECTION, SymbolicLinkName) + Length;
        if (OutBufferSize < *BytesReturned)
            return MM_STATUS_MORE_ENTRIES;
        Connection->Size = *BytesReturned;
        Connection->Pin = Filter->Links[PinId].Pin;
        CopyMemory(Connection->SymbolicLinkName, Filter->Links[PinId].Name, Length);
        return MM_STATUS_SUCCESS;
    }
    return MM_STATUS_UNSUCCESSFUL;
}

/* The hardware says how its filters are connected. Nothing it says may stop the system */
static VOID TestCards(PMIXER_CONTEXT Context)
{
    MIXER_STATUS Status;
    MIXERCAPSW Caps;
    ULONG i, Mixer, Filter, PinCount;

    OnePath = FALSE;
    Context->Control = ControlCard;
    for (i = 0; i < ARRAYSIZE(Cards); i++)
    {
        Card = &Cards[i];
        Context->MixerContext = NULL;
        Status = MMixerInitialize(Context, EnumCard, (PVOID)1);
        ok(Status == MM_STATUS_SUCCESS, "%s: MMixerInitialize returned %d\n", Card->Name, Status);
        ok(MMixerGetCount(Context) == Card->Mixers, "%s: got %lu mixers\n", Card->Name, MMixerGetCount(Context));
        ok(MMixerGetWaveOutCount(Context) == Card->WaveOut, "%s: got %lu wave out devices\n", Card->Name, MMixerGetWaveOutCount(Context));
        ok(MMixerGetWaveInCount(Context) == Card->WaveIn, "%s: got %lu wave in devices\n", Card->Name, MMixerGetWaveInCount(Context));
        PinCount = 0;
        for (Filter = 0; Filter < ARRAYSIZE(Card->Filters); Filter++)
            PinCount += Card->Filters[Filter].PinCount;
        for (Mixer = 0; Mixer < MMixerGetCount(Context); Mixer++)
        {
            ZeroMemory(&Caps, sizeof(Caps));
            Status = MMixerGetCapabilities(Context, Mixer, &Caps);
            ok(Status == MM_STATUS_SUCCESS, "%s: MMixerGetCapabilities returned %d\n", Card->Name, Status);
            /* A pin that belongs to no path, like the microphone jack, has a line of its own */
            if (i == 0)
                ok(Caps.cDestinations == 3, "%s: got %lu destinations\n", Card->Name, Caps.cDestinations);
            else
                ok(Caps.cDestinations >= 1 && Caps.cDestinations <= PinCount, "%s: got %lu destinations\n", Card->Name, Caps.cDestinations);
        }
    }
}

START_TEST(MixerLibrary)
{
    MIXER_CONTEXT Context = { sizeof(Context) };
    MIXER_STATUS Status;
    MIXERCAPSW Caps;

    Context.Alloc = Alloc;
    Context.Control = Control;
    Context.Free = Free;
    Context.Open = Open;
    Context.Close = Close;
    Context.Copy = Copy;
    Context.OpenKey = OpenKey;
    Context.QueryKeyValue = QueryKeyValue;
    Context.CloseKey = CloseKey;
    Context.AllocEventData = AllocEventData;
    Context.FreeEventData = FreeEventData;

    /* A filter whose topology cannot be read is skipped, not used */
    Status = MMixerInitialize(&Context, Enum, (PVOID)1);
    ok(Status == MM_STATUS_SUCCESS, "MMixerInitialize returned %d\n", Status);
    ok(TopologyQueries > 0, "The topology was never queried\n");
    ok(MMixerGetCount(&Context) == 0, "Got %lu mixers\n", MMixerGetCount(&Context));
    ok(MMixerGetWaveOutCount(&Context) == 0, "Got %lu wave out devices\n", MMixerGetWaveOutCount(&Context));
    ok(MMixerGetWaveInCount(&Context) == 0, "Got %lu wave in devices\n", MMixerGetWaveInCount(&Context));

    /* The render half of a filter works without its capture half */
    Context.Control = ControlRender;
    Context.MixerContext = NULL;
    Status = MMixerInitialize(&Context, Enum, (PVOID)1);
    ok(Status == MM_STATUS_SUCCESS, "MMixerInitialize returned %d\n", Status);
    ok(MMixerGetCount(&Context) == 1, "Got %lu mixers\n", MMixerGetCount(&Context));
    ok(MMixerGetWaveOutCount(&Context) == 1, "Got %lu wave out devices\n", MMixerGetWaveOutCount(&Context));
    ok(MMixerGetWaveInCount(&Context) == 0, "Got %lu wave in devices\n", MMixerGetWaveInCount(&Context));
    ZeroMemory(&Caps, sizeof(Caps));
    Status = MMixerGetCapabilities(&Context, 0, &Caps);
    ok(Status == MM_STATUS_SUCCESS, "MMixerGetCapabilities returned %d\n", Status);
    ok(Caps.wMid == MM_MICROSOFT, "Got manufacturer %u\n", Caps.wMid);
    ok(Caps.cDestinations >= 1 && Caps.cDestinations < 100, "Got %lu destinations\n", Caps.cDestinations);

    /* A path that ends in the same filter */
    OnePath = TRUE;
    Context.MixerContext = NULL;
    Status = MMixerInitialize(&Context, Enum, (PVOID)1);
    ok(Status == MM_STATUS_SUCCESS, "MMixerInitialize returned %d\n", Status);
    ok(MMixerGetCount(&Context) == 1, "Got %lu mixers\n", MMixerGetCount(&Context));
    ok(MMixerGetWaveOutCount(&Context) == 1, "Got %lu wave out devices\n", MMixerGetWaveOutCount(&Context));
    ZeroMemory(&Caps, sizeof(Caps));
    Status = MMixerGetCapabilities(&Context, 0, &Caps);
    ok(Status == MM_STATUS_SUCCESS, "MMixerGetCapabilities returned %d\n", Status);
    ok(Caps.cDestinations == 1, "Got %lu destinations\n", Caps.cDestinations);

    TestCards(&Context);
}
