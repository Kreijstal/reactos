/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the render pin of a USB audio device
 */

#include <apitest.h>

#include <windef.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>
#include <winreg.h>
#include <winioctl.h>
#include <mmsystem.h>
#include <setupapi.h>
#include <ks.h>
#include <ksmedia.h>
#include <math.h>

#define RATE        48000
#define FRAME_BYTES 7000 /* neither whole milliseconds nor a power of two */
#define FRAMES      16

typedef struct
{
    KSPIN_CONNECT Connect;
    KSDATAFORMAT_WAVEFORMATEX Format;
} CONNECT;

static HANDLE OpenUsbFilter(void)
{
    static const GUID Category = {STATIC_KSCATEGORY_AUDIO};
    BYTE Buffer[sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) + MAX_PATH * sizeof(WCHAR)];
    SP_DEVICE_INTERFACE_DETAIL_DATA_W *Detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)Buffer;
    SP_DEVICE_INTERFACE_DATA Interface = { sizeof(Interface) };
    HANDLE Filter = INVALID_HANDLE_VALUE;
    HDEVINFO DevInfo;
    DWORD i;

    DevInfo = SetupDiGetClassDevsW(&Category, NULL, NULL, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (DevInfo == INVALID_HANDLE_VALUE)
        return Filter;
    Detail->cbSize = sizeof(*Detail);
    for (i = 0; Filter == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(DevInfo, NULL, &Category, i, &Interface); i++)
    {
        if (SetupDiGetDeviceInterfaceDetailW(DevInfo, &Interface, Detail, sizeof(Buffer), NULL, NULL) &&
            !_wcsnicmp(Detail->DevicePath + 4, L"usb#", 4))
        {
            Filter = CreateFileW(Detail->DevicePath, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            ok(Filter != INVALID_HANDLE_VALUE, "Cannot open %ls: %lu\n", Detail->DevicePath, GetLastError());
        }
    }
    SetupDiDestroyDeviceInfoList(DevInfo);
    return Filter;
}

static DWORD SyncIoctl(HANDLE Handle, DWORD Code, PVOID In, DWORD InSize, PVOID Out, DWORD OutSize)
{
    OVERLAPPED Overlapped = { 0 };
    DWORD Returned, Error = NO_ERROR;

    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!DeviceIoControl(Handle, Code, In, InSize, Out, OutSize, &Returned, &Overlapped))
        Error = GetLastError();
    if (Error == ERROR_IO_PENDING)
        Error = GetOverlappedResult(Handle, &Overlapped, &Returned, TRUE) ? NO_ERROR : GetLastError();
    CloseHandle(Overlapped.hEvent);
    return Error;
}

static BOOL PinProperty(HANDLE Filter, ULONG PinId, ULONG Id, PVOID Data, ULONG Size)
{
    static const GUID Set = {STATIC_KSPROPSETID_Pin};
    KSP_PIN Property;

    ZeroMemory(&Property, sizeof(Property));
    Property.Property.Set = Set;
    Property.Property.Id = Id;
    Property.Property.Flags = KSPROPERTY_TYPE_GET;
    Property.PinId = PinId;
    return SyncIoctl(Filter, IOCTL_KS_PROPERTY, &Property, sizeof(Property), Data, Size) == NO_ERROR;
}

static ULONG FindRenderPin(HANDLE Filter)
{
    KSPIN_COMMUNICATION Communication;
    KSPIN_DATAFLOW DataFlow;
    ULONG Count = 0, i;

    ok(PinProperty(Filter, 0, KSPROPERTY_PIN_CTYPES, &Count, sizeof(Count)), "No pin count\n");
    for (i = 0; i < Count; i++)
    {
        if (PinProperty(Filter, i, KSPROPERTY_PIN_DATAFLOW, &DataFlow, sizeof(DataFlow)) &&
            PinProperty(Filter, i, KSPROPERTY_PIN_COMMUNICATION, &Communication, sizeof(Communication)) &&
            DataFlow == KSPIN_DATAFLOW_IN && Communication == KSPIN_COMMUNICATION_SINK)
        {
            return i;
        }
    }
    return ~0UL;
}

static void InitConnect(CONNECT *Connect, ULONG PinId)
{
    static const GUID Interface = {STATIC_KSINTERFACESETID_Standard};
    static const GUID Medium = {STATIC_KSMEDIUMSETID_Standard};
    static const GUID MajorFormat = {STATIC_KSDATAFORMAT_TYPE_AUDIO};
    static const GUID SubFormat = {STATIC_KSDATAFORMAT_SUBTYPE_PCM};
    static const GUID Specifier = {STATIC_KSDATAFORMAT_SPECIFIER_WAVEFORMATEX};
    static const WAVEFORMATEX Wave = { WAVE_FORMAT_PCM, 2, RATE, RATE * 4, 4, 16, 0 };

    ZeroMemory(Connect, sizeof(*Connect));
    Connect->Connect.Interface.Set = Interface;
    Connect->Connect.Interface.Id = KSINTERFACE_STANDARD_STREAMING;
    Connect->Connect.Medium.Set = Medium;
    Connect->Connect.Medium.Id = KSMEDIUM_TYPE_ANYINSTANCE;
    Connect->Connect.Priority.PriorityClass = KSPRIORITY_NORMAL;
    Connect->Connect.Priority.PrioritySubClass = 1;
    Connect->Format.DataFormat.FormatSize = sizeof(KSDATAFORMAT) + sizeof(WAVEFORMATEX);
    Connect->Format.DataFormat.SampleSize = Wave.nBlockAlign;
    Connect->Format.DataFormat.MajorFormat = MajorFormat;
    Connect->Format.DataFormat.SubFormat = SubFormat;
    Connect->Format.DataFormat.Specifier = Specifier;
    Connect->Format.WaveFormatEx = Wave;
    Connect->Connect.PinId = PinId;
}

static DWORD SetPinState(HANDLE Pin, KSSTATE State)
{
    static const GUID Set = {STATIC_KSPROPSETID_Connection};
    KSPROPERTY Property;

    ZeroMemory(&Property, sizeof(Property));
    Property.Set = Set;
    Property.Id = KSPROPERTY_CONNECTION_STATE;
    Property.Flags = KSPROPERTY_TYPE_SET;
    return SyncIoctl(Pin, IOCTL_KS_PROPERTY, &Property, sizeof(Property), &State, sizeof(State));
}

static HANDLE CreateRenderPin(HANDLE Filter, ULONG PinId)
{
    HANDLE Pin = INVALID_HANDLE_VALUE;
    CONNECT Connect;
    DWORD Error;

    InitConnect(&Connect, PinId);
    Error = KsCreatePin(Filter, &Connect.Connect, GENERIC_WRITE, &Pin);
    ok(Error == ERROR_SUCCESS, "KsCreatePin returned %lu\n", Error);
    return Error == ERROR_SUCCESS ? Pin : INVALID_HANDLE_VALUE;
}

typedef struct
{
    KSSTREAM_HEADER Header;
    OVERLAPPED Overlapped;
    SHORT Samples[FRAME_BYTES / sizeof(SHORT)];
    BOOL Pending;
} FRAME;

static ULONG Position;

static void QueueFrame(HANDLE Pin, FRAME *Frame)
{
    DWORD Returned, Error = NO_ERROR;
    ULONG i;

    /* 1000 Hz on both channels */
    for (i = 0; i < ARRAYSIZE(Frame->Samples); i++, Position++)
        Frame->Samples[i] = (SHORT)(10000 * sin((Position / 2) % 48 * 6.283185307 / 48));

    ZeroMemory(&Frame->Header, sizeof(Frame->Header));
    Frame->Header.Size = sizeof(Frame->Header);
    Frame->Header.Data = Frame->Samples;
    Frame->Header.FrameExtent = sizeof(Frame->Samples);
    Frame->Header.DataUsed = sizeof(Frame->Samples);
    Frame->Header.PresentationTime.Numerator = 1;
    Frame->Header.PresentationTime.Denominator = 1;
    ResetEvent(Frame->Overlapped.hEvent);
    if (!DeviceIoControl(Pin, IOCTL_KS_WRITE_STREAM, NULL, 0, &Frame->Header, sizeof(Frame->Header), &Returned, &Frame->Overlapped))
        Error = GetLastError();
    Frame->Pending = (Error == NO_ERROR || Error == ERROR_IO_PENDING);
    ok(Frame->Pending, "IOCTL_KS_WRITE_STREAM failed: %lu\n", Error);
}

/* One frame that does not end tells enough */
static DWORD Timeout = 10000;

static DWORD WaitFrame(HANDLE Pin, FRAME *Frame)
{
    DWORD Returned, Wait;

    if (!Frame->Pending)
        return NO_ERROR;
    Wait = WaitForSingleObject(Frame->Overlapped.hEvent, Timeout);
    ok(Wait == WAIT_OBJECT_0, "A frame does not end\n");
    if (Wait != WAIT_OBJECT_0)
    {
        Timeout = 100;
        return ERROR_TIMEOUT;
    }
    Frame->Pending = FALSE;
    return GetOverlappedResult(Pin, &Frame->Overlapped, &Returned, FALSE) ? NO_ERROR : GetLastError();
}

static void TestFormats(HANDLE Filter, ULONG PinId)
{
    static const WAVEFORMATEX Tests[] =
    {
        { WAVE_FORMAT_PCM, 2, 44101, 44101 * 4, 4, 16, 0 },
        { WAVE_FORMAT_PCM, 3, RATE, RATE * 6, 6, 16, 0 },
        { WAVE_FORMAT_PCM, 2, RATE, RATE * 2, 2, 8, 0 },
        { WAVE_FORMAT_PCM, 2, RATE, RATE * 4, 0, 16, 0 },
        { WAVE_FORMAT_PCM, 2, RATE, 0, 0, 0, 0 },
    };
    HANDLE Pin;
    CONNECT Connect;
    DWORD Error;
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Tests); i++)
    {
        InitConnect(&Connect, PinId);
        Connect.Format.WaveFormatEx = Tests[i];
        Pin = INVALID_HANDLE_VALUE;
        Error = KsCreatePin(Filter, &Connect.Connect, GENERIC_WRITE, &Pin);
        ok(Error != ERROR_SUCCESS, "Format %lu: the pin was created\n", i);
        if (Error == ERROR_SUCCESS)
            CloseHandle(Pin);
    }
}

static BOOL GetVolume(HANDLE Filter, ULONG NodeId, LONG Channel)
{
    static const GUID Set = {STATIC_KSPROPSETID_Audio};
    KSNODEPROPERTY_AUDIO_CHANNEL Property;
    LONG Volume;

    ZeroMemory(&Property, sizeof(Property));
    Property.NodeProperty.Property.Set = Set;
    Property.NodeProperty.Property.Id = KSPROPERTY_AUDIO_VOLUMELEVEL;
    Property.NodeProperty.Property.Flags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY;
    Property.NodeProperty.NodeId = NodeId;
    Property.Channel = Channel;
    return SyncIoctl(Filter, IOCTL_KS_PROPERTY, &Property, sizeof(Property), &Volume, sizeof(Volume)) == NO_ERROR;
}

/* A closed pin exists until its last frame ends, and plays what the device has */
static void WaitPinClosed(HANDLE Filter, ULONG PinId)
{
    KSPIN_CINSTANCES Instances = { 0, ~0UL };
    ULONG Start = GetTickCount();

    while (PinProperty(Filter, PinId, KSPROPERTY_PIN_CINSTANCES, &Instances, sizeof(Instances)) &&
           Instances.CurrentCount != 0 && GetTickCount() - Start < 5000)
    {
        Sleep(1);
    }
    ok(Instances.CurrentCount == 0, "%lu pins are left\n", Instances.CurrentCount);
}

/* Mixers read the volume of one channel after the other until that fails */
static void TestChannels(HANDLE Filter)
{
    ULONG NodeId, Found = 0;
    LONG Channel;

    for (NodeId = 0; NodeId < 32; NodeId++)
    {
        for (Channel = 0; Channel < 32 && GetVolume(Filter, NodeId, Channel); Channel++);
        if (Channel == 0)
            continue;
        Found++;
        ok(Channel < 32, "Node %lu has a volume for every channel\n", NodeId);
        ok(!GetVolume(Filter, NodeId, 1000), "Node %lu has channel 1000\n", NodeId);
        trace("Node %lu has %ld channels\n", NodeId, Channel);
    }
    if (!Found)
        skip("The device has no volume\n");
}

/* Plays a second. The time shows that the device plays the frames at its rate */
static void TestPlay(HANDLE Filter, ULONG PinId, FRAME *Frames)
{
    const ULONG Total = RATE * 4 / FRAME_BYTES;
    ULONG Time, i;
    HANDLE Pin;
    DWORD Error;

    Pin = CreateRenderPin(Filter, PinId);
    if (Pin == INVALID_HANDLE_VALUE)
        return;

    ok(SetPinState(Pin, KSSTATE_ACQUIRE) == NO_ERROR, "KSSTATE_ACQUIRE failed\n");
    ok(SetPinState(Pin, KSSTATE_PAUSE) == NO_ERROR, "KSSTATE_PAUSE failed\n");

    /* these wait until the pin runs */
    for (i = 0; i < FRAMES; i++)
        QueueFrame(Pin, &Frames[i]);
    Time = GetTickCount();
    ok(SetPinState(Pin, KSSTATE_RUN) == NO_ERROR, "KSSTATE_RUN failed\n");
    for (i = 0; i < Total; i++)
    {
        Error = WaitFrame(Pin, &Frames[i % FRAMES]);
        ok(Error == NO_ERROR, "Frame %lu failed: %lu\n", i, Error);
        if (Error == ERROR_TIMEOUT)
            break;
        if (i + FRAMES < Total)
            QueueFrame(Pin, &Frames[i % FRAMES]);
    }
    ok(SetPinState(Pin, KSSTATE_PAUSE) == NO_ERROR, "KSSTATE_PAUSE failed\n");
    ok(SetPinState(Pin, KSSTATE_STOP) == NO_ERROR, "KSSTATE_STOP failed\n");
    Time = GetTickCount() - Time;
    ok(Time > 900 && Time < 1500, "A second of sound took %lu ms\n", Time);
    trace("A second of sound took %lu ms\n", Time);
    ok(CloseHandle(Pin), "CloseHandle failed: %lu\n", GetLastError());
    for (i = 0; i < FRAMES; i++)
        WaitFrame(NULL, &Frames[i]);
}

/* The handle is closed while the device plays */
static void TestClose(HANDLE Filter, ULONG PinId, FRAME *Frames)
{
    HANDLE Pin = CreateRenderPin(Filter, PinId);
    ULONG Time, i;

    if (Pin == INVALID_HANDLE_VALUE)
        return;
    ok(SetPinState(Pin, KSSTATE_RUN) == NO_ERROR, "KSSTATE_RUN failed\n");
    for (i = 0; i < FRAMES; i++)
        QueueFrame(Pin, &Frames[i]);
    Sleep(50);
    Time = GetTickCount();
    ok(CloseHandle(Pin), "CloseHandle failed: %lu\n", GetLastError());
    Time = GetTickCount() - Time;
    ok(Time < 1000, "CloseHandle took %lu ms\n", Time);
    for (i = 0; i < FRAMES; i++)
    {
        ok(WaitForSingleObject(Frames[i].Overlapped.hEvent, Timeout) == WAIT_OBJECT_0, "Frame %lu does not end\n", i);
        Frames[i].Pending = FALSE;
    }
}

/* Somebody unplugs the device while it plays. All frames must end */
static void TestUnplug(HANDLE Filter, ULONG PinId, FRAME *Frames)
{
    HANDLE Pin = CreateRenderPin(Filter, PinId);
    DWORD Error = NO_ERROR, Returned;
    ULONG i;

    if (Pin == INVALID_HANDLE_VALUE)
        return;
    ok(SetPinState(Pin, KSSTATE_RUN) == NO_ERROR, "KSSTATE_RUN failed\n");
    for (i = 0; i < FRAMES; i++)
        QueueFrame(Pin, &Frames[i]);
    printf("Unplug the device: UAGONE\n");
    fflush(stdout);
    for (i = 0; i < 60 * RATE * 4 / FRAME_BYTES && Error == NO_ERROR; i++)
    {
        Error = WaitFrame(Pin, &Frames[i % FRAMES]);
        if (Error == NO_ERROR)
        {
            if (!DeviceIoControl(Pin, IOCTL_KS_WRITE_STREAM, NULL, 0, &Frames[i % FRAMES].Header, sizeof(KSSTREAM_HEADER),
                                 &Returned, &Frames[i % FRAMES].Overlapped))
            {
                Error = GetLastError();
            }
            Frames[i % FRAMES].Pending = (Error == NO_ERROR || Error == ERROR_IO_PENDING);
            if (Error == ERROR_IO_PENDING)
                Error = NO_ERROR;
        }
    }
    ok(Error != NO_ERROR && Error != ERROR_TIMEOUT, "The frames ended with %lu\n", Error);
    trace("The frames ended with %lu\n", Error);
    for (i = 0; i < FRAMES; i++)
        WaitFrame(Pin, &Frames[i]);
    ok(CloseHandle(Pin), "CloseHandle failed: %lu\n", GetLastError());
}

START_TEST(UsbAudioPin)
{
    CHAR **Arguments;
    FRAME *Frames;
    HANDLE Filter;
    ULONG PinId, i;

    Filter = OpenUsbFilter();
    if (Filter == INVALID_HANDLE_VALUE)
    {
        skip("No USB audio device\n");
        return;
    }

    PinId = FindRenderPin(Filter);
    if (PinId == ~0UL)
    {
        skip("The USB audio device has no output\n");
        CloseHandle(Filter);
        return;
    }

    Frames = VirtualAlloc(NULL, FRAMES * sizeof(FRAME), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    for (i = 0; i < FRAMES; i++)
        Frames[i].Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);

    if (winetest_get_mainargs(&Arguments) >= 3)
    {
        TestUnplug(Filter, PinId, Frames);
    }
    else
    {
        TestChannels(Filter);
        TestFormats(Filter, PinId);
        TestPlay(Filter, PinId, Frames);
        TestClose(Filter, PinId, Frames);
        WaitPinClosed(Filter, PinId);
        TestPlay(Filter, PinId, Frames);
    }

    for (i = 0; i < FRAMES; i++)
        CloseHandle(Frames[i].Overlapped.hEvent);
    VirtualFree(Frames, 0, MEM_RELEASE);
    CloseHandle(Filter);
}
