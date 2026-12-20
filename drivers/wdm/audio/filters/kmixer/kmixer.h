#ifndef _KMIXER_PCH_
#define _KMIXER_PCH_

#include <portcls.h>

#define TAG_KMIXER 'XIMK'

/* Pin 0 takes one client stream each, pin 1 feeds the device pin */
#define KMIXER_SINK_PIN     0
#define KMIXER_SOURCE_PIN   1

/* The mixer writes the device this many periods ahead */
#define KMIXER_PERIOD_MS    10
#define KMIXER_SLOTS        4

typedef struct
{
    KSDEVICE_HEADER KsDeviceHeader;
}KMIXER_DEVICE_EXT, *PKMIXER_DEVICE_EXT;

struct _KMIXER_SOURCE;

/* One open of the mixer: the streams it mixes and the pin it mixes them to */
typedef struct _KMIXER_FILTER
{
    KSOBJECT_HEADER ObjectHeader;               /* must be first */
    KSOBJECT_CREATE_ITEM CreateItem;
    KSPIN_LOCK Lock;                            /* guards everything below and every stream */
    LIST_ENTRY SinkList;
    struct _KMIXER_SOURCE *Source;
}KMIXER_FILTER, *PKMIXER_FILTER;

/* A client stream */
typedef struct _KMIXER_SINK
{
    KSOBJECT_HEADER ObjectHeader;               /* must be first */
    LIST_ENTRY Entry;
    PKMIXER_FILTER Filter;
    PFILE_OBJECT FilterFileObject;

    ULONG SampleRate;
    ULONG Channels;
    ULONG BlockAlign;
    ULONG ContainerBytes;
    BOOLEAN Float;
    ULONG AvgBytesPerSec;

    KSSTATE State;
    LIST_ENTRY IrpList;                         /* queued writes, the head one being played */
    ULONG Chunk;                                /* position in the head write */
    ULONG Offset;
    ULONGLONG BytesQueued;
    ULONGLONG BytesConsumed;

    ULONG Step;                                 /* source frames per mixed frame, 16.16 */
    ULONG Frac;
    LONG Prev[2];
    LONG Cur[2];
}KMIXER_SINK, *PKMIXER_SINK;

typedef struct _KMIXER_SLOT
{
    struct _KMIXER_SOURCE *Source;
    KSSTREAM_HEADER Header;
    PSHORT Buffer;
    BOOLEAN Busy;
}KMIXER_SLOT, *PKMIXER_SLOT;

/* The output to the device pin */
typedef struct _KMIXER_SOURCE
{
    KSOBJECT_HEADER ObjectHeader;               /* must be first */
    PKMIXER_FILTER Filter;
    PFILE_OBJECT FilterFileObject;
    PFILE_OBJECT DevicePin;
    ULONG SampleRate;
    ULONG Frames;                               /* per period */
    KSSTATE DeviceState;
    KEVENT Wake;
    volatile LONG Stop;
    volatile LONG InFlight;
    PVOID Thread;
    PLONG Accumulator;
    KMIXER_SLOT Slots[KMIXER_SLOTS];
}KMIXER_SOURCE, *PKMIXER_SOURCE;

NTSTATUS
NTAPI
KMixAllocateDeviceHeader(
    IN PKMIXER_DEVICE_EXT DeviceExtension);

NTSTATUS
CreatePin(
    IN PKMIXER_FILTER Filter,
    IN PIRP Irp);

#endif /* _KMIXER_PCH_ */
