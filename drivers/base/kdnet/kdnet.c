/*
 * PROJECT:     ReactOS Kernel Debugger over Network
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Boot-time AMD64 KDNET transport for Ethernet adapters
 */

/*
 * This is the generic half of KDNET: ARP, IPv4/UDP, the KDNET crypto and the
 * KD packet session.  The adapter itself is driven by a KDNET extensibility
 * module (kd_<PCI class>_<PCI vendor>.dll) through Microsoft's extensibility
 * interface, sdk/include/reactos/kdnetextensibility.h.  FreeLoader picks the
 * module from the debug NIC's PCI identity and binds it as kdstub.dll, which
 * is the name this transport imports KdInitializeLibrary from - exactly what
 * winload does for Windows' kdnet.dll.
 */

#define NOEXTAPI
#include <ntifs.h>
#include <ntstrsafe.h>
#include <intrin.h>
#include <stdarg.h>
#include <ndk/halfuncs.h>
#include <ndk/inbvfuncs.h>
#include <ndk/ldrtypes.h>
#include <arc/arc.h>
#include <reactos/windbgkd.h>
#include <reactos/kddll.h>
#include <reactos/kdprotocol.h>
#include <reactos/kdnetprotocol.h>
#include <reactos/kdnetshare.h>
#include <reactos/kdnetshareddata.h>
#include <reactos/kdnetextensibility.h>
#include <reactos/kdnetrosctl.h>

#ifdef _WIN64
/*
 * The extensibility ABI, as Windows 11 22H2+ in-box modules use it (read from
 * their KdInitializeLibrary and register accesses): a module built against
 * these offsets must work here, and ours on Windows.
 */
C_ASSERT(FIELD_OFFSET(KDNET_EXTENSIBILITY_IMPORTS, SetHiberRange) == 0xb0);
C_ASSERT(FIELD_OFFSET(KDNET_EXTENSIBILITY_IMPORTS, KdNetErrorStatus) == 0xf8);
C_ASSERT(FIELD_OFFSET(KDNET_EXTENSIBILITY_IMPORTS, KdNetErrorString) == 0x100);
C_ASSERT(FIELD_OFFSET(KDNET_EXTENSIBILITY_EXPORTS, KdInitializeController) == 0x08);
C_ASSERT(FIELD_OFFSET(KDNET_EXTENSIBILITY_EXPORTS, KdGetHardwareContextSize) == 0x50);
C_ASSERT(FIELD_OFFSET(DEBUG_DEVICE_DESCRIPTOR, VendorID) == 0x0a);
C_ASSERT(FIELD_OFFSET(DEBUG_DEVICE_DESCRIPTOR, BaseClass) == 0x0e);
C_ASSERT(FIELD_OFFSET(DEBUG_DEVICE_DESCRIPTOR, Memory.Length) == 0xc0);
#endif

#define IEEE_802_ADDR_LENGTH         6
#define MINIMUM_FRAME_SIZE          60
#define MAXIMUM_FRAME_SIZE        1514

#define KDNET_ETH_HEADER_SIZE       14
#define KDNET_IPV4_HEADER_SIZE      20
#define KDNET_UDP_HEADER_SIZE        8
#define KDNET_ETH_MTU             1500
#define KDNET_IP_FRAGMENT_DATA    1480
#define KDNET_FRAME_CAPACITY      1514
#define KDNET_PACKET_CAPACITY     4128
#define KDNET_DATAGRAM_CAPACITY   (KDNET_PACKET_CAPACITY + KDNET_UDP_HEADER_SIZE)
#define KDNET_REASSEMBLY_CAPACITY 8192
#define KDNET_REASSEMBLY_BLOCKS   (KDNET_REASSEMBLY_CAPACITY / 8)
#define KDNET_REASSEMBLY_MAP_SIZE (KDNET_REASSEMBLY_BLOCKS / 8)
#define KDNET_POLL_DELAY_US         50
#define KDNET_SHORT_WAIT_POLLS    5000
#define KDNET_LONG_WAIT_POLLS    20000
/*
 * As on Windows, the debugger does not have to be there when the target boots:
 * the transport comes up as soon as the adapter does, and the handshake is
 * retried from the break-in poll until a debugger answers.  Boot only gives an
 * already-listening debugger this many Poke rounds (each waits at most
 * LONG_WAIT_POLLS) so it still sees the boot from the start, and a debugger
 * that is not there costs the boot a couple of seconds, not the whole session.
 */
#define KDNET_BOOT_ATTACH_ROUNDS     2
/* While no debugger is attached, the break-in poll sends one Poke (or ARP
 * request) this often, in 100 ns interrupt-time units. */
#define KDNET_ATTACH_PROBE_INTERVAL (10 * 1000 * 1000)
#define KDNET_DIAGNOSTIC_PORT    50001
#define KDNET_DIAGNOSTIC_CHUNK    1024
#define KDNET_TRACE_BUFFER_SIZE   8192
#define KDNET_HARVEST_LINE_SIZE    768
#define KDNET_HARVEST_COMMAND_SIZE 128
#define KDNET_HARVEST_PREFIX       "KDNET-HARVEST/1 "

#define KDNET_HARVEST_STATUS       0x00000001
#define KDNET_HARVEST_NIC          0x00000002
#define KDNET_HARVEST_PCI          0x00000004
#define KDNET_HARVEST_LOADER       0x00000008
#define KDNET_HARVEST_COMMANDS     0x00000010
#define KDNET_HARVEST_USB          0x00000020
#define KDNET_HARVEST_ALL          (KDNET_HARVEST_STATUS | \
                                    KDNET_HARVEST_NIC | \
                                    KDNET_HARVEST_PCI | \
                                    KDNET_HARVEST_LOADER | \
                                    KDNET_HARVEST_COMMANDS | \
                                    KDNET_HARVEST_USB)

#define ETHERTYPE_IPV4          0x0800
#define ETHERTYPE_ARP           0x0806
#define ARP_HARDWARE_ETHERNET   0x0001
#define ARP_OPERATION_REQUEST   0x0001
#define ARP_OPERATION_REPLY     0x0002
#define IP_PROTOCOL_UDP             17
#define IP_FLAG_MORE_FRAGMENTS  0x2000
#define IP_FRAGMENT_OFFSET_MASK 0x1fff

typedef struct _KDNET_TRANSPORT
{
    PLOADER_PARAMETER_BLOCK LoaderBlock;
    DEBUG_DEVICE_DESCRIPTOR Device;

    /* The extensibility module and the state shared with it.  Hardware is the
     * module's context (Device.Memory); every module routine but
     * KdInitializeController takes it as its adapter argument. */
    KDNET_EXTENSIBILITY_IMPORTS Imports;
    KDNET_EXTENSIBILITY_EXPORTS Exports;
    KDNET_SHARED_DATA Shared;
    PVOID Hardware;
    BOOLEAN ModuleReady;
    UCHAR LinkState;
    NTSTATUS ModuleErrorStatus;
    PWCHAR ModuleErrorString;
    ULONG ModuleHardwareId;

    /* The receive packet currently held.  Released explicitly, so a frame the
     * OS-side poll leaves for the debugger stays at the head of the queue. */
    BOOLEAN RxHeld;
    ULONG RxHandle;
    const UCHAR *RxFrame;
    ULONG RxLength;

    /* A transmit packet reserved by the OS side and not yet sent.  If the
     * debugger stops the machine inside that window it sends the packet as
     * padding first, or every later transmit would queue behind it. */
    BOOLEAN TxReserved;
    ULONG TxReservedHandle;
    KDNET_CRYPTO_CONTEXT Crypto;
    KD_PACKET_SESSION Session;

    ULONG TargetIp;
    ULONG HostIp;
    USHORT Port;
    USHORT IpIdentifier;
    ULONGLONG SendSequence;
    UCHAR HostMac[IEEE_802_ADDR_LENGTH];
    UCHAR TargetMac[IEEE_802_ADDR_LENGTH];
    UCHAR ClientKey[KDNET_CLIENT_KEY_SIZE];
    BOOLEAN HostMacValid;
    /* The adapter is up and the transport is usable (sharing included).  It
     * says nothing about a debugger: that is DebuggerAttached. */
    BOOLEAN Initialized;
    /* A debugger answered a Poke (or spoke with this session's keys) and has
     * not since been given up on.  Mirrored into KdDebuggerNotPresent. */
    BOOLEAN DebuggerAttached;
    BOOLEAN BreakInPending;

    /* The Poke this boot announces itself with.  One client key per boot, so
     * a debugger that is already talking to us sees a repeated Poke as a
     * retry rather than a new target. */
    UCHAR Poke[KDNET_CONTROL_POKE_SIZE];
    ULONG PokeLength;
    BOOLEAN PokeReady;
    BOOLEAN ProbeSent;
    ULONGLONG LastProbeTime;

    /* Adapter sharing.  ShareEnabled reflects /KDNETSHARE and is decided once,
     * during option parsing; Share is allocated only when a miniport actually
     * registers, so a boot without the option carries no share state at all
     * and the only cost on the debugger's paths is one NULL pointer test. */
    BOOLEAN ShareEnabled;
    struct _KDNET_SHARE_STATE *Share;

    ULONG HarvestFlags;
    ULONG HarvestRequestId;
    ULONG HarvestActiveId;
    ULONG HarvestCommandsReceived;
    ULONG HarvestResponsesSent;
    ULONGLONG FramesSent;
    ULONGLONG FramesReceived;
    ULONGLONG FramesDropped;

    CHAR TraceBuffer[KDNET_TRACE_BUFFER_SIZE];
    ULONG TraceLength;
    ULONG TraceFlushed;

    UCHAR Packet[KDNET_PACKET_CAPACITY];
    UCHAR SendPacket[KDNET_PACKET_CAPACITY];
    UCHAR InnerPacket[KD_PACKET_HEADER_SIZE + KD_PACKET_MAX_PAYLOAD];
    UCHAR LastInnerPacket[KD_PACKET_HEADER_SIZE + KD_PACKET_MAX_PAYLOAD];
    ULONG LastInnerPacketLength;
    UCHAR UdpDatagram[KDNET_DATAGRAM_CAPACITY];
    UCHAR Frame[KDNET_FRAME_CAPACITY];

    UCHAR Reassembly[KDNET_REASSEMBLY_CAPACITY];
    UCHAR ReassemblyMap[KDNET_REASSEMBLY_MAP_SIZE];
    USHORT ReassemblyId;
    ULONG ReassemblySource;
    ULONG ReassemblyLength;
    BOOLEAN ReassemblyActive;
    BOOLEAN ReassemblyLastSeen;
} KDNET_TRANSPORT;

static KDNET_TRANSPORT KdNet;

static VOID
KdNetEmitTrace(_In_ PCSTR Message)
{
    InbvEnableDisplayString(TRUE);
    HalDisplayString(Message);

    while (*Message != ANSI_NULL && KdNet.TraceLength < sizeof(KdNet.TraceBuffer))
        KdNet.TraceBuffer[KdNet.TraceLength++] = *Message++;
}

static VOID
KdNetTrace(_In_ PCSTR Message)
{
    CHAR Buffer[256];

    if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                      sizeof(Buffer),
                                      "[KDNET] %s\r\n",
                                      Message)))
    {
        KdNetEmitTrace(Buffer);
    }

}

static VOID
KdNetTraceStatus(_In_ PCSTR Stage, _In_ NTSTATUS Status)
{
    CHAR Buffer[192];

    if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                      sizeof(Buffer),
                                      "[KDNET] %s: 0x%08lx\r\n",
                                      Stage,
                                      Status)))
    {
        KdNetEmitTrace(Buffer);
    }

}

static VOID
KdNetTraceConfiguration(VOID)
{
    CHAR Buffer[192];

    if (NT_SUCCESS(RtlStringCbPrintfA(
            Buffer,
            sizeof(Buffer),
            "[KDNET] static IPv4 (no DHCP): target %lu.%lu.%lu.%lu "
            "-> host %lu.%lu.%lu.%lu UDP %u\r\n",
            (KdNet.TargetIp >> 24) & 0xff,
            (KdNet.TargetIp >> 16) & 0xff,
            (KdNet.TargetIp >> 8) & 0xff,
            KdNet.TargetIp & 0xff,
            (KdNet.HostIp >> 24) & 0xff,
            (KdNet.HostIp >> 16) & 0xff,
            (KdNet.HostIp >> 8) & 0xff,
            KdNet.HostIp & 0xff,
            KdNet.Port)))
    {
        KdNetEmitTrace(Buffer);
    }

    if (NT_SUCCESS(RtlStringCbPrintfA(
            Buffer,
            sizeof(Buffer),
            "[KDNET] harvest flags 0x%08lx, command UDP %u\r\n",
            KdNet.HarvestFlags,
            KDNET_DIAGNOSTIC_PORT)))
    {
        KdNetEmitTrace(Buffer);
    }
}

static VOID
KdNetTraceDevice(_In_ PCSTR Name)
{
    CHAR Buffer[192];
    ULONG Index;

    if (NT_SUCCESS(RtlStringCbPrintfA(
            Buffer,
            sizeof(Buffer),
            "[KDNET] %s found: PCI %lu:%lu vendor %04x device %04x, "
            "DMA VA %p PA %08lx:%08lx length %lu\r\n",
            Name,
            KdNet.Device.Bus,
            KdNet.Device.Slot,
            KdNet.Device.VendorID,
            KdNet.Device.DeviceID,
            KdNet.Device.Memory.VirtualAddress,
            KdNet.Device.Memory.Start.HighPart,
            KdNet.Device.Memory.Start.LowPart,
            KdNet.Device.Memory.Length)))
    {
        KdNetEmitTrace(Buffer);
    }

    for (Index = 0; Index < MAXIMUM_DEBUG_BARS; ++Index)
    {
        if (!KdNet.Device.BaseAddress[Index].Valid)
            continue;
        if (NT_SUCCESS(RtlStringCbPrintfA(
                Buffer,
                sizeof(Buffer),
                "[KDNET] BAR%lu: type %u address %p length 0x%lx\r\n",
                Index,
                KdNet.Device.BaseAddress[Index].Type,
                KdNet.Device.BaseAddress[Index].TranslatedAddress,
                KdNet.Device.BaseAddress[Index].Length)))
        {
            KdNetEmitTrace(Buffer);
        }
    }
}

static VOID
KdNetTraceMac(_In_ PCSTR Label,
              _In_reads_(IEEE_802_ADDR_LENGTH) const UCHAR *Address)
{
    CHAR Buffer[128];

    if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                      sizeof(Buffer),
                                      "[KDNET] %s %02x:%02x:%02x:%02x:%02x:%02x\r\n",
                                      Label,
                                      Address[0], Address[1], Address[2],
                                      Address[3], Address[4], Address[5])))
    {
        KdNetEmitTrace(Buffer);
    }
}

static USHORT
KdNetReadBe16(_In_reads_(2) const UCHAR *Buffer)
{
    return (USHORT)(((USHORT)Buffer[0] << 8) | Buffer[1]);
}

static ULONG
KdNetReadBe32(_In_reads_(4) const UCHAR *Buffer)
{
    return ((ULONG)Buffer[0] << 24) | ((ULONG)Buffer[1] << 16) |
           ((ULONG)Buffer[2] << 8) | Buffer[3];
}

static VOID
KdNetWriteBe16(_Out_writes_(2) UCHAR *Buffer, _In_ USHORT Value)
{
    Buffer[0] = (UCHAR)(Value >> 8);
    Buffer[1] = (UCHAR)Value;
}

static VOID
KdNetWriteBe32(_Out_writes_(4) UCHAR *Buffer, _In_ ULONG Value)
{
    Buffer[0] = (UCHAR)(Value >> 24);
    Buffer[1] = (UCHAR)(Value >> 16);
    Buffer[2] = (UCHAR)(Value >> 8);
    Buffer[3] = (UCHAR)Value;
}

static BOOLEAN
KdNetIsSpace(_In_ CHAR Character)
{
    return Character == 0 || Character == ' ' || Character == '\t' ||
           Character == '\r' || Character == '\n' || Character == '/';
}

static CHAR
KdNetUpper(_In_ CHAR Character)
{
    if (Character >= 'a' && Character <= 'z')
        return (CHAR)(Character - ('a' - 'A'));
    return Character;
}

static const CHAR *
KdNetFindOption(_In_opt_ const CHAR *Options, _In_ const CHAR *Name)
{
    const CHAR *Current;
    ULONG Index;

    if (Options == NULL)
        return NULL;

    for (Current = Options; *Current != 0; ++Current)
    {
        if (Current != Options && !KdNetIsSpace(Current[-1]))
            continue;

        for (Index = 0; Name[Index] != 0; ++Index)
        {
            if (KdNetUpper(Current[Index]) != KdNetUpper(Name[Index]))
                break;
        }
        if (Name[Index] == 0 && Current[Index] == '=')
            return Current + Index + 1;
    }
    return NULL;
}

/* KdNetFindOption only matches "NAME=value" forms.  Valueless switches such as
 * /KDNETSHARE need their own lookup: the name must be followed by a separator
 * (KdNetIsSpace counts the terminating NUL and the next option's '/'), so
 * /KDNETSHARE does not match a hypothetical /KDNETSHAREFOO. */
static BOOLEAN
KdNetHasFlag(_In_opt_ const CHAR *Options, _In_ const CHAR *Name)
{
    const CHAR *Current;
    ULONG Index;

    if (Options == NULL)
        return FALSE;

    for (Current = Options; *Current != 0; ++Current)
    {
        if (Current != Options && !KdNetIsSpace(Current[-1]))
            continue;

        for (Index = 0; Name[Index] != 0; ++Index)
        {
            if (KdNetUpper(Current[Index]) != KdNetUpper(Name[Index]))
                break;
        }
        if (Name[Index] == 0 && KdNetIsSpace(Current[Index]))
            return TRUE;
    }
    return FALSE;
}

static BOOLEAN
KdNetParseUnsigned(_In_ const CHAR *Text, _Out_ PULONG Value)
{
    ULONG Result = 0;
    ULONG Digits = 0;

    while (*Text >= '0' && *Text <= '9')
    {
        if (Result > (MAXULONG - (ULONG)(*Text - '0')) / 10)
            return FALSE;
        Result = Result * 10 + (ULONG)(*Text++ - '0');
        ++Digits;
    }
    if (Digits == 0 || (!KdNetIsSpace(*Text) && *Text != 0))
        return FALSE;
    *Value = Result;
    return TRUE;
}

static BOOLEAN
KdNetParseIpv4(_In_ const CHAR *Text, _Out_ PULONG Address)
{
    ULONG Part, Result = 0;
    ULONG Index;

    for (Index = 0; Index < 4; ++Index)
    {
        Part = 0;
        if (*Text < '0' || *Text > '9')
            return FALSE;
        do
        {
            Part = Part * 10 + (ULONG)(*Text++ - '0');
            if (Part > 255)
                return FALSE;
        } while (*Text >= '0' && *Text <= '9');

        Result = (Result << 8) | Part;
        if (Index != 3)
        {
            if (*Text++ != '.')
                return FALSE;
        }
    }
    if (!KdNetIsSpace(*Text) && *Text != 0)
        return FALSE;
    *Address = Result;
    return TRUE;
}

static LONG
KdNetHexDigit(_In_ CHAR Character)
{
    if (Character >= '0' && Character <= '9')
        return Character - '0';
    Character = KdNetUpper(Character);
    if (Character >= 'A' && Character <= 'F')
        return Character - 'A' + 10;
    return -1;
}

static BOOLEAN
KdNetParseMac(_In_ const CHAR *Text,
              _Out_writes_(IEEE_802_ADDR_LENGTH) UCHAR *Address)
{
    ULONG Index;
    LONG High, Low;

    for (Index = 0; Index < IEEE_802_ADDR_LENGTH; ++Index)
    {
        High = KdNetHexDigit(*Text++);
        Low = KdNetHexDigit(*Text++);
        if (High < 0 || Low < 0)
            return FALSE;
        Address[Index] = (UCHAR)((High << 4) | Low);
        if (Index != IEEE_802_ADDR_LENGTH - 1)
        {
            if (*Text != ':' && *Text != '-')
                return FALSE;
            ++Text;
        }
    }
    return KdNetIsSpace(*Text) || *Text == 0;
}

static BOOLEAN
KdNetCopyOption(_In_ const CHAR *Text,
                _Out_writes_(Capacity) CHAR *Buffer,
                _In_ ULONG Capacity)
{
    ULONG Length = 0;

    if (Capacity == 0)
        return FALSE;
    while (!KdNetIsSpace(*Text) && *Text != 0)
    {
        if (Length + 1 >= Capacity)
            return FALSE;
        Buffer[Length++] = *Text++;
    }
    if (Length == 0)
        return FALSE;
    Buffer[Length] = 0;
    return TRUE;
}

static BOOLEAN
KdNetOptionTokenEquals(_In_reads_(Length) const CHAR *Token,
                       _In_ ULONG Length,
                       _In_ PCSTR Expected)
{
    ULONG Index;

    for (Index = 0; Index < Length && Expected[Index] != ANSI_NULL; ++Index)
    {
        if (KdNetUpper(Token[Index]) != KdNetUpper(Expected[Index]))
            return FALSE;
    }
    return Index == Length && Expected[Index] == ANSI_NULL;
}

static BOOLEAN
KdNetParseHarvestFlags(_In_ const CHAR *Text, _Out_ PULONG Flags)
{
    const CHAR *Token;
    ULONG Length, Result = 0;

    while (!KdNetIsSpace(*Text) && *Text != ANSI_NULL)
    {
        Token = Text;
        while (*Text != ',' && *Text != '+' &&
               !KdNetIsSpace(*Text) && *Text != ANSI_NULL)
        {
            ++Text;
        }
        Length = (ULONG)(Text - Token);
        if (Length == 0)
            return FALSE;

        if (KdNetOptionTokenEquals(Token, Length, "ALL"))
            Result |= KDNET_HARVEST_ALL;
        else if (KdNetOptionTokenEquals(Token, Length, "STATUS"))
            Result |= KDNET_HARVEST_STATUS;
        else if (KdNetOptionTokenEquals(Token, Length, "NIC"))
            Result |= KDNET_HARVEST_NIC;
        else if (KdNetOptionTokenEquals(Token, Length, "PCI"))
            Result |= KDNET_HARVEST_PCI;
        else if (KdNetOptionTokenEquals(Token, Length, "USB"))
            Result |= KDNET_HARVEST_USB;
        else if (KdNetOptionTokenEquals(Token, Length, "LOADER"))
            Result |= KDNET_HARVEST_LOADER;
        else if (KdNetOptionTokenEquals(Token, Length, "COMMANDS"))
            Result |= KDNET_HARVEST_COMMANDS;
        else if (!KdNetOptionTokenEquals(Token, Length, "NONE") &&
                 !KdNetOptionTokenEquals(Token, Length, "OFF"))
            return FALSE;

        if (*Text == ',' || *Text == '+')
            ++Text;
    }

    *Flags = Result;
    return TRUE;
}

static USHORT
KdNetIpChecksum(_In_reads_bytes_(Length) const UCHAR *Buffer, _In_ ULONG Length)
{
    ULONG Sum = 0;

    while (Length >= 2)
    {
        Sum += KdNetReadBe16(Buffer);
        Buffer += 2;
        Length -= 2;
    }
    if (Length != 0)
        Sum += (ULONG)*Buffer << 8;
    while ((Sum >> 16) != 0)
        Sum = (Sum & 0xffff) + (Sum >> 16);
    return (USHORT)~Sum;
}

/*
 * The import table handed to the extensibility module.  A module has no
 * imports of its own (it also runs in the boot environment, where there is no
 * kernel), so these are the only routines it can reach.  Every one of them
 * must be safe with the other processors frozen and interrupts disabled.
 */

/* PCI configuration mechanism 1, byte by byte, so any offset and length work.
 * The HAL's phase-0 accessors are INIT code and gone after boot, while a
 * module reaches config space again whenever the debugger re-initializes it. */
static ULONG
KdNetPciConfigAccess(_In_ ULONG BusNumber,
                     _In_ ULONG SlotNumber,
                     _Inout_updates_bytes_(Length) PUCHAR Buffer,
                     _In_ ULONG Offset,
                     _In_ ULONG Length,
                     _In_ BOOLEAN Write)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    PCI_SLOT_NUMBER Slot;
    ULONG Index, Address;

    Slot.u.AsULONG = SlotNumber;
    if (BusNumber > 0xff || Offset >= 0x100 || Length > 0x100 - Offset)
        return 0;

    for (Index = 0; Index < Length; ++Index)
    {
        Address = 0x80000000 | (BusNumber << 16) |
                  (Slot.u.bits.DeviceNumber << 11) |
                  (Slot.u.bits.FunctionNumber << 8) |
                  ((Offset + Index) & 0xfc);
        WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xcf8, Address);
        if (Write)
        {
            WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)(0xcfc + ((Offset + Index) & 3)),
                             Buffer[Index]);
        }
        else
        {
            Buffer[Index] =
                READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)(0xcfc + ((Offset + Index) & 3)));
        }
    }
    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xcf8, 0);
    return Length;
#else
    return 0;
#endif
}

static ULONG NTAPI
KdNetImportGetPciData(_In_ ULONG BusNumber, _In_ ULONG SlotNumber,
                      _Out_writes_bytes_(Length) PVOID Buffer,
                      _In_ ULONG Offset, _In_ ULONG Length)
{
    return KdNetPciConfigAccess(BusNumber, SlotNumber, Buffer, Offset, Length, FALSE);
}

static ULONG NTAPI
KdNetImportSetPciData(_In_ ULONG BusNumber, _In_ ULONG SlotNumber,
                      _In_reads_bytes_(Length) PVOID Buffer,
                      _In_ ULONG Offset, _In_ ULONG Length)
{
    return KdNetPciConfigAccess(BusNumber, SlotNumber, Buffer, Offset, Length, TRUE);
}

static PHYSICAL_ADDRESS NTAPI
KdNetImportGetPhysicalAddress(_In_ PVOID Va)
{
    return MmGetPhysicalAddress(Va);
}

static VOID NTAPI
KdNetImportStall(_In_ ULONG Microseconds)
{
    KeStallExecutionProcessor(Microseconds);
}

static UCHAR NTAPI KdNetImportReadRegisterUChar(_In_ PUCHAR Register)
{ return READ_REGISTER_UCHAR(Register); }
static USHORT NTAPI KdNetImportReadRegisterUShort(_In_ PUSHORT Register)
{ return READ_REGISTER_USHORT(Register); }
static ULONG NTAPI KdNetImportReadRegisterULong(_In_ PULONG Register)
{ return READ_REGISTER_ULONG(Register); }
static ULONG64 NTAPI KdNetImportReadRegisterULong64(_In_ ULONG64 *Register)
{ return *(volatile ULONG64 *)Register; }
static VOID NTAPI KdNetImportWriteRegisterUChar(_In_ PUCHAR Register, _In_ UCHAR Value)
{ WRITE_REGISTER_UCHAR(Register, Value); }
static VOID NTAPI KdNetImportWriteRegisterUShort(_In_ PUSHORT Register, _In_ USHORT Value)
{ WRITE_REGISTER_USHORT(Register, Value); }
static VOID NTAPI KdNetImportWriteRegisterULong(_In_ PULONG Register, _In_ ULONG Value)
{ WRITE_REGISTER_ULONG(Register, Value); }
static VOID NTAPI KdNetImportWriteRegisterULong64(_In_ ULONG64 *Register, _In_ ULONG64 Value)
{ *(volatile ULONG64 *)Register = Value; KeMemoryBarrier(); }
static UCHAR NTAPI KdNetImportReadPortUChar(_In_ PUCHAR Port)
{ return READ_PORT_UCHAR(Port); }
static USHORT NTAPI KdNetImportReadPortUShort(_In_ PUSHORT Port)
{ return READ_PORT_USHORT(Port); }
static ULONG NTAPI KdNetImportReadPortULong(_In_ PULONG Port)
{ return READ_PORT_ULONG(Port); }
/* There is no 64-bit port access; two dword accesses is what a caller can
 * mean by it. */
static ULONG64 NTAPI KdNetImportReadPortULong64(_In_ ULONG64 *Port)
{
    return READ_PORT_ULONG((PULONG)Port) |
           ((ULONG64)READ_PORT_ULONG((PULONG)Port + 1) << 32);
}
static VOID NTAPI KdNetImportWritePortUChar(_In_ PUCHAR Port, _In_ UCHAR Value)
{ WRITE_PORT_UCHAR(Port, Value); }
static VOID NTAPI KdNetImportWritePortUShort(_In_ PUSHORT Port, _In_ USHORT Value)
{ WRITE_PORT_USHORT(Port, Value); }
static VOID NTAPI KdNetImportWritePortULong(_In_ PULONG Port, _In_ ULONG Value)
{ WRITE_PORT_ULONG(Port, Value); }
static VOID NTAPI KdNetImportWritePortULong64(_In_ PULONG Port, _In_ ULONG64 Value)
{
    WRITE_PORT_ULONG(Port, (ULONG)Value);
    WRITE_PORT_ULONG(Port + 1, (ULONG)(Value >> 32));
}

/* Exported by ntoskrnl, declared by no public header. */
NTKERNELAPI VOID NTAPI
PoSetHiberRange(_In_opt_ PVOID HiberContext, _In_ ULONG Flags,
                _Inout_ PVOID StartPage, _In_ ULONG Length, _In_ ULONG PageTag);

static VOID NTAPI
KdNetImportSetHiberRange(_In_opt_ PVOID MemoryMap, _In_ ULONG Flags,
                         _In_ PVOID Address, _In_ ULONG_PTR Length, _In_ ULONG Tag)
{
    PoSetHiberRange(MemoryMap, Flags, Address, (ULONG)Length, Tag);
}

static VOID NTAPI
KdNetImportBugCheckEx(_In_ ULONG BugCheckCode,
                      _In_ ULONG_PTR Parameter1, _In_ ULONG_PTR Parameter2,
                      _In_ ULONG_PTR Parameter3, _In_ ULONG_PTR Parameter4)
{
    KeBugCheckEx(BugCheckCode, Parameter1, Parameter2, Parameter3, Parameter4);
}

static PVOID NTAPI
KdNetImportMapPhysicalMemory64(_In_ PHYSICAL_ADDRESS PhysicalAddress,
                               _In_ ULONG NumberPages,
                               _In_ BOOLEAN FlushCurrentTLB)
{
    return KdMapPhysicalMemory64(PhysicalAddress, NumberPages, FlushCurrentTLB);
}

static VOID NTAPI
KdNetImportUnmapVirtualAddress(_In_ PVOID VirtualAddress,
                               _In_ ULONG NumberPages,
                               _In_ BOOLEAN FlushCurrentTLB)
{
    KdUnmapVirtualAddress(VirtualAddress, NumberPages, FlushCurrentTLB);
}

static ULONG64 NTAPI
KdNetImportReadCycleCounter(_Out_opt_ PULONG64 Frequency)
{
    if (Frequency != NULL)
        *Frequency = (ULONG64)KeGetCurrentPrcb()->MHz * 1000000;
    return __rdtsc();
}

/* The module's diagnostics join the transport trace: boot screen and the
 * plaintext diagnostic port.  Never DbgPrint - that would re-enter KD. */
static VOID __cdecl
KdNetImportDbgPrintf(_In_ PCHAR Format, ...)
{
    CHAR Body[192];
    CHAR Line[224];
    va_list Arguments;
    size_t Length;

    va_start(Arguments, Format);
    if (!NT_SUCCESS(RtlStringCbVPrintfA(Body, sizeof(Body), Format, Arguments)))
    {
        va_end(Arguments);
        return;
    }
    va_end(Arguments);

    /* Modules end their lines with '\n'; the trace wants "\r\n". */
    Length = strlen(Body);
    while (Length > 0 && (Body[Length - 1] == '\n' || Body[Length - 1] == '\r'))
        Body[--Length] = ANSI_NULL;
    if (NT_SUCCESS(RtlStringCbPrintfA(Line, sizeof(Line), "[KDNET] %s\r\n", Body)))
        KdNetEmitTrace(Line);
}

static VOID
KdNetBuildImportTable(VOID)
{
    PKDNET_EXTENSIBILITY_IMPORTS Imports = &KdNet.Imports;

    Imports->FunctionCount = KDNET_EXT_IMPORTS;
    Imports->Exports = &KdNet.Exports;
    KdNet.Exports.FunctionCount = KDNET_EXT_EXPORTS;

    Imports->GetPciDataByOffset = KdNetImportGetPciData;
    Imports->SetPciDataByOffset = KdNetImportSetPciData;
    Imports->GetPhysicalAddress = KdNetImportGetPhysicalAddress;
    Imports->StallExecutionProcessor = KdNetImportStall;
    Imports->ReadRegisterUChar = KdNetImportReadRegisterUChar;
    Imports->ReadRegisterUShort = KdNetImportReadRegisterUShort;
    Imports->ReadRegisterULong = KdNetImportReadRegisterULong;
    Imports->ReadRegisterULong64 = KdNetImportReadRegisterULong64;
    Imports->WriteRegisterUChar = KdNetImportWriteRegisterUChar;
    Imports->WriteRegisterUShort = KdNetImportWriteRegisterUShort;
    Imports->WriteRegisterULong = KdNetImportWriteRegisterULong;
    Imports->WriteRegisterULong64 = KdNetImportWriteRegisterULong64;
    Imports->ReadPortUChar = KdNetImportReadPortUChar;
    Imports->ReadPortUShort = KdNetImportReadPortUShort;
    Imports->ReadPortULong = KdNetImportReadPortULong;
    Imports->ReadPortULong64 = KdNetImportReadPortULong64;
    Imports->WritePortUChar = KdNetImportWritePortUChar;
    Imports->WritePortUShort = KdNetImportWritePortUShort;
    Imports->WritePortULong = KdNetImportWritePortULong;
    Imports->WritePortULong64 = KdNetImportWritePortULong64;
    Imports->SetHiberRange = KdNetImportSetHiberRange;
    Imports->BugCheckEx = KdNetImportBugCheckEx;
    Imports->MapPhysicalMemory64 = KdNetImportMapPhysicalMemory64;
    Imports->UnmapVirtualAddress = KdNetImportUnmapVirtualAddress;
    Imports->ReadCycleCounter = KdNetImportReadCycleCounter;
    Imports->KdNetDbgPrintf = (KDNET_DBGPRINT)KdNetImportDbgPrintf;
    Imports->VmbusInitialize = NULL;
    Imports->GetHypervisorVendorId = NULL;
    Imports->ExecutionEnvironment = 0;
    Imports->KdNetErrorStatus = &KdNet.ModuleErrorStatus;
    Imports->KdNetErrorString = &KdNet.ModuleErrorString;
    Imports->KdNetHardwareID = &KdNet.ModuleHardwareId;
}

/*
 * The identity of a ring-lock owner.  ReactOS's ntoskrnl does not export
 * KeGetCurrentProcessorNumberEx, so inside a kernel DLL the deprecated inline
 * is the one actually available - and it is only a gs-relative byte read, which
 * cannot fail and is safe at any IRQL, including the HIGH_LEVEL the ring lock
 * runs at.
 */
FORCEINLINE
LONG
KdNetCurrentProcessor(VOID)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    return (LONG)KeGetCurrentProcessorNumber();
#pragma GCC diagnostic pop
}

/*
 * The freeze of the other processors is an NMI on amd64, so HIGH_LEVEL does
 * not keep it out. The kernel can put it off for a processor; the caller runs
 * at HIGH_LEVEL and may not wait for another processor in between.
 */
#ifdef _M_AMD64
NTKERNELAPI VOID NTAPI KiDeferFreeze(VOID);
NTKERNELAPI VOID NTAPI KiAllowFreeze(VOID);
#define KdNetDeferFreeze()  KiDeferFreeze()
#define KdNetAllowFreeze()  KiAllowFreeze()
#else
#define KdNetDeferFreeze()  ((VOID)0)
#define KdNetAllowFreeze()  ((VOID)0)
#endif

/* The ring lock, defined with the rest of the sharing code further down; the
 * hardware paths below are its first users. */
static BOOLEAN KdNetRingAcquireDebugger(_Out_ PKIRQL OldIrql, _Out_ PLONG Generation);
static BOOLEAN KdNetRingTryAcquire(_Out_ PKIRQL OldIrql, _Out_ PLONG Generation);
static VOID KdNetRingRelease(_In_ KIRQL OldIrql, _In_ LONG Generation);
static BOOLEAN KdNetRingStolen(_In_ LONG Generation);

/*
 * Reserve a transmit packet, waiting at most Polls * KDNET_POLL_DELAY_US.
 * The debugger can afford a quarter of a second; the OS data path, which runs
 * at HIGH_LEVEL, cannot, and passes a much smaller bound.
 */
static BOOLEAN
KdNetHardwareReserveTx(_Out_ PULONG Handle, _In_ ULONG Polls)
{
    ULONG Poll;

    for (Poll = 0; ; ++Poll)
    {
        if (NT_SUCCESS(KdNet.Exports.KdGetTxPacket(KdNet.Hardware, Handle)))
            return TRUE;
        if (Poll + 1 >= Polls)
            return FALSE;
        KeStallExecutionProcessor(KDNET_POLL_DELAY_US);
    }
}

static BOOLEAN
KdNetHardwareCommitTx(_In_ ULONG Handle,
                      _In_reads_bytes_(Length) const UCHAR *Frame,
                      _In_ ULONG Length,
                      _In_ BOOLEAN Async)
{
    PUCHAR Packet;
    ULONG Capacity;

    Packet = KdNet.Exports.KdGetPacketAddress(KdNet.Hardware, Handle);
    Capacity = KdNet.Exports.KdGetPacketLength(KdNet.Hardware, Handle);
    if (Packet == NULL || Capacity < MINIMUM_FRAME_SIZE || Length > Capacity)
    {
        /* The handle is ours either way; send it empty rather than strand
         * every later packet behind it. */
        Length = 0;
    }
    else
    {
        RtlCopyMemory(Packet, Frame, Length);
    }
    if (Length < MINIMUM_FRAME_SIZE)
    {
        if (Packet != NULL && Capacity >= MINIMUM_FRAME_SIZE)
            RtlZeroMemory(Packet + Length, MINIMUM_FRAME_SIZE - Length);
        if (Length == 0)
        {
            KdNet.Exports.KdSendTxPacket(KdNet.Hardware, Handle | TRANSMIT_ASYNC,
                                         MINIMUM_FRAME_SIZE);
            return FALSE;
        }
        Length = MINIMUM_FRAME_SIZE;
    }
    if (Async)
        Handle |= TRANSMIT_ASYNC;
    return NT_SUCCESS(KdNet.Exports.KdSendTxPacket(KdNet.Hardware, Handle, Length));
}

/* An OS-side transmit was interrupted between reserve and send by a debugger
 * stop.  Send the reserved packet as zero padding (nobody accepts an
 * all-zero frame) so the debugger's own packets are not queued behind it;
 * the OS side then finds TxReserved clear and drops its frame. */
static VOID
KdNetHardwareFlushReservedTx(VOID)
{
    PUCHAR Packet;

    if (!KdNet.TxReserved)
        return;
    KdNet.TxReserved = FALSE;
    Packet = KdNet.Exports.KdGetPacketAddress(KdNet.Hardware, KdNet.TxReservedHandle);
    if (Packet != NULL)
        RtlZeroMemory(Packet, MINIMUM_FRAME_SIZE);
    KdNet.Exports.KdSendTxPacket(KdNet.Hardware,
                                 KdNet.TxReservedHandle | TRANSMIT_ASYNC,
                                 MINIMUM_FRAME_SIZE);
}

static BOOLEAN
KdNetHardwareSend(_In_reads_bytes_(Length) const UCHAR *Frame, _In_ ULONG Length)
{
    BOOLEAN Sent = FALSE;
    KIRQL OldIrql;
    LONG Generation;
    ULONG Handle;

    if (Length > MAXIMUM_FRAME_SIZE)
        return FALSE;

    /* Every debugger transmit funnels through here, so this is where the
     * transmit ring is serialised against the OS side.  The acquire is
     * recursive: the answer-ARP-from-inside-receive path passes through. */
    if (!KdNetRingAcquireDebugger(&OldIrql, &Generation))
    {
        ++KdNet.FramesDropped;
        return FALSE;
    }

    KdNetHardwareFlushReservedTx();
    if (KdNetHardwareReserveTx(&Handle, KDNET_SHORT_WAIT_POLLS))
        Sent = KdNetHardwareCommitTx(Handle, Frame, Length, FALSE);
    if (Sent)
        ++KdNet.FramesSent;
    else
        ++KdNet.FramesDropped;

    KdNetRingRelease(OldIrql, Generation);
    return Sent;
}

/*
 * The next received frame, without consuming it: until it is released, the
 * same frame is returned again.  This is what lets the OS-side poll leave a
 * debugger frame at the head of the queue for the debugger to read in wire
 * order, whatever the module does with its own ring.
 */
static BOOLEAN
KdNetHardwareReceive(_Outptr_result_bytebuffer_(*Length) const UCHAR **Frame,
                     _Out_ PULONG Length)
{
    PVOID Packet;
    ULONG Handle, PacketLength;

    if (!KdNet.RxHeld)
    {
        if (!NT_SUCCESS(KdNet.Exports.KdGetRxPacket(KdNet.Hardware,
                                                    &Handle,
                                                    &Packet,
                                                    &PacketLength)))
        {
            return FALSE;
        }
        KdNet.RxHeld = TRUE;
        KdNet.RxHandle = Handle;
        KdNet.RxFrame = Packet;
        KdNet.RxLength = PacketLength;
        ++KdNet.FramesReceived;
    }
    *Frame = KdNet.RxFrame;
    *Length = KdNet.RxLength;
    return TRUE;
}

static VOID
KdNetHardwareReleaseReceive(VOID)
{
    if (!KdNet.RxHeld)
        return;
    KdNet.RxHeld = FALSE;
    KdNet.Exports.KdReleaseRxPacket(KdNet.Hardware, KdNet.RxHandle);
}

static VOID
KdNetBuildEthernetHeader(_Out_writes_(KDNET_ETH_HEADER_SIZE) UCHAR *Frame,
                         _In_reads_(IEEE_802_ADDR_LENGTH) const UCHAR *Destination,
                         _In_ USHORT EtherType)
{
    RtlCopyMemory(Frame, Destination, IEEE_802_ADDR_LENGTH);
    RtlCopyMemory(Frame + IEEE_802_ADDR_LENGTH,
                  KdNet.TargetMac,
                  IEEE_802_ADDR_LENGTH);
    KdNetWriteBe16(Frame + 12, EtherType);
}

static BOOLEAN
KdNetSendArp(_In_ USHORT Operation,
             _In_reads_(IEEE_802_ADDR_LENGTH) const UCHAR *Destination,
             _In_reads_(IEEE_802_ADDR_LENGTH) const UCHAR *TargetHardware)
{
    UCHAR *Arp = KdNet.Frame + KDNET_ETH_HEADER_SIZE;

    KdNetBuildEthernetHeader(KdNet.Frame, Destination, ETHERTYPE_ARP);
    KdNetWriteBe16(Arp, ARP_HARDWARE_ETHERNET);
    KdNetWriteBe16(Arp + 2, ETHERTYPE_IPV4);
    Arp[4] = IEEE_802_ADDR_LENGTH;
    Arp[5] = 4;
    KdNetWriteBe16(Arp + 6, Operation);
    RtlCopyMemory(Arp + 8, KdNet.TargetMac, IEEE_802_ADDR_LENGTH);
    KdNetWriteBe32(Arp + 14, KdNet.TargetIp);
    RtlCopyMemory(Arp + 18, TargetHardware, IEEE_802_ADDR_LENGTH);
    KdNetWriteBe32(Arp + 24, KdNet.HostIp);
    return KdNetHardwareSend(KdNet.Frame, KDNET_ETH_HEADER_SIZE + 28);
}

static VOID
KdNetHandleArp(_In_reads_bytes_(Length) const UCHAR *Frame, _In_ ULONG Length)
{
    const UCHAR *Arp;
    USHORT Operation;

    if (Length < KDNET_ETH_HEADER_SIZE + 28)
        return;
    Arp = Frame + KDNET_ETH_HEADER_SIZE;
    if (KdNetReadBe16(Arp) != ARP_HARDWARE_ETHERNET ||
        KdNetReadBe16(Arp + 2) != ETHERTYPE_IPV4 ||
        Arp[4] != IEEE_802_ADDR_LENGTH || Arp[5] != 4)
    {
        return;
    }

    Operation = KdNetReadBe16(Arp + 6);
    if (KdNetReadBe32(Arp + 14) == KdNet.HostIp)
    {
        RtlCopyMemory(KdNet.HostMac, Arp + 8, IEEE_802_ADDR_LENGTH);
        KdNet.HostMacValid = TRUE;
    }

    if (Operation == ARP_OPERATION_REQUEST &&
        KdNetReadBe32(Arp + 14) == KdNet.HostIp &&
        KdNetReadBe32(Arp + 24) == KdNet.TargetIp)
    {
        KdNetSendArp(ARP_OPERATION_REPLY, Arp + 8, Arp + 8);
    }
}

static BOOLEAN
KdNetSendUdpToPort(_In_reads_bytes_(PayloadLength) const UCHAR *Payload,
                   _In_ ULONG PayloadLength,
                   _In_ USHORT Port)
{
    UCHAR *Ip, *Udp;
    ULONG DatagramLength, Offset, FragmentLength, FrameLength;
    USHORT FragmentField, Identifier;

    if (!KdNet.HostMacValid || PayloadLength > KDNET_PACKET_CAPACITY)
        return FALSE;

    Udp = KdNet.UdpDatagram;
    KdNetWriteBe16(Udp, Port);
    KdNetWriteBe16(Udp + 2, Port);
    KdNetWriteBe16(Udp + 4, (USHORT)(KDNET_UDP_HEADER_SIZE + PayloadLength));
    KdNetWriteBe16(Udp + 6, 0);
    RtlCopyMemory(Udp + KDNET_UDP_HEADER_SIZE, Payload, PayloadLength);
    DatagramLength = KDNET_UDP_HEADER_SIZE + PayloadLength;
    Identifier = ++KdNet.IpIdentifier;

    for (Offset = 0; Offset < DatagramLength; Offset += FragmentLength)
    {
        FragmentLength = DatagramLength - Offset;
        if (FragmentLength > KDNET_IP_FRAGMENT_DATA)
            FragmentLength = KDNET_IP_FRAGMENT_DATA;

        KdNetBuildEthernetHeader(KdNet.Frame, KdNet.HostMac, ETHERTYPE_IPV4);
        Ip = KdNet.Frame + KDNET_ETH_HEADER_SIZE;
        RtlZeroMemory(Ip, KDNET_IPV4_HEADER_SIZE);
        Ip[0] = 0x45;
        KdNetWriteBe16(Ip + 2, (USHORT)(KDNET_IPV4_HEADER_SIZE + FragmentLength));
        KdNetWriteBe16(Ip + 4, Identifier);
        FragmentField = (USHORT)(Offset / 8);
        if (Offset + FragmentLength < DatagramLength)
            FragmentField |= IP_FLAG_MORE_FRAGMENTS;
        KdNetWriteBe16(Ip + 6, FragmentField);
        Ip[8] = 64;
        Ip[9] = IP_PROTOCOL_UDP;
        KdNetWriteBe32(Ip + 12, KdNet.TargetIp);
        KdNetWriteBe32(Ip + 16, KdNet.HostIp);
        KdNetWriteBe16(Ip + 10, KdNetIpChecksum(Ip, KDNET_IPV4_HEADER_SIZE));
        RtlCopyMemory(Ip + KDNET_IPV4_HEADER_SIZE,
                      KdNet.UdpDatagram + Offset,
                      FragmentLength);
        FrameLength = KDNET_ETH_HEADER_SIZE + KDNET_IPV4_HEADER_SIZE + FragmentLength;
        if (!KdNetHardwareSend(KdNet.Frame, FrameLength))
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN
KdNetSendUdp(_In_reads_bytes_(PayloadLength) const UCHAR *Payload,
             _In_ ULONG PayloadLength)
{
    return KdNetSendUdpToPort(Payload, PayloadLength, KdNet.Port);
}

static VOID
KdNetFlushDiagnostics(VOID)
{
    ULONG Length;

    if (!KdNet.HostMacValid || !KdNet.ModuleReady)
        return;

    while (KdNet.TraceFlushed < KdNet.TraceLength)
    {
        Length = KdNet.TraceLength - KdNet.TraceFlushed;
        if (Length > KDNET_DIAGNOSTIC_CHUNK)
            Length = KDNET_DIAGNOSTIC_CHUNK;
        if (!KdNetSendUdpToPort((const UCHAR *)KdNet.TraceBuffer +
                                    KdNet.TraceFlushed,
                                Length,
                                KDNET_DIAGNOSTIC_PORT))
        {
            return;
        }
        KdNet.TraceFlushed += Length;
    }

    /* Reuse the buffer after a complete drain instead of going silent at 8 KiB. */
    KdNet.TraceLength = 0;
    KdNet.TraceFlushed = 0;
}

static VOID
KdNetHarvestPrintf(_In_ PCSTR Format, ...)
{
    CHAR Body[KDNET_HARVEST_LINE_SIZE - 64];
    CHAR Line[KDNET_HARVEST_LINE_SIZE];
    va_list Arguments;

    va_start(Arguments, Format);
    if (!NT_SUCCESS(RtlStringCbVPrintfA(Body,
                                        sizeof(Body),
                                        Format,
                                        Arguments)))
    {
        va_end(Arguments);
        return;
    }
    va_end(Arguments);

    if (!NT_SUCCESS(RtlStringCbPrintfA(Line,
                                       sizeof(Line),
                                       "[KDNET-HARVEST/%lu] %s\r\n",
                                       KdNet.HarvestActiveId,
                                       Body)))
    {
        return;
    }

    if (KdNetSendUdpToPort((const UCHAR *)Line,
                           (ULONG)strlen(Line),
                           KDNET_DIAGNOSTIC_PORT))
    {
        ++KdNet.HarvestResponsesSent;
    }
    else
    {
        KdNetEmitTrace(Line);
    }
}

static VOID
KdNetHarvestUnicodeString(_In_opt_ PCUNICODE_STRING Source,
                          _Out_writes_(Capacity) PCHAR Destination,
                          _In_ ULONG Capacity)
{
    ULONG Characters, Index;
    WCHAR Character;

    if (Capacity == 0)
        return;
    Destination[0] = ANSI_NULL;
    if (Source == NULL || Source->Buffer == NULL)
        return;

    Characters = Source->Length / sizeof(WCHAR);
    if (Characters >= Capacity)
        Characters = Capacity - 1;
    for (Index = 0; Index < Characters; ++Index)
    {
        Character = Source->Buffer[Index];
        Destination[Index] = Character >= 0x20 && Character <= 0x7e ?
                                 (CHAR)Character : '?';
    }
    Destination[Characters] = ANSI_NULL;
}

/*
 * The extensibility module FreeLoader bound as kdstub.dll, by its real file
 * name - the one record of which module actually ran.
 */
static VOID
KdNetModuleFileName(_Out_writes_(Capacity) PCHAR Name, _In_ ULONG Capacity)
{
    static const UNICODE_STRING StubName = RTL_CONSTANT_STRING(L"kdstub.dll");
    PLIST_ENTRY Entry;
    PLDR_DATA_TABLE_ENTRY Module;
    UNICODE_STRING FileName;
    USHORT Start;

    Name[0] = ANSI_NULL;
    if (KdNet.LoaderBlock == NULL)
        return;
    for (Entry = KdNet.LoaderBlock->LoadOrderListHead.Flink;
         Entry != &KdNet.LoaderBlock->LoadOrderListHead;
         Entry = Entry->Flink)
    {
        Module = CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (!RtlEqualUnicodeString(&Module->BaseDllName, &StubName, TRUE))
            continue;

        /* FullDllName ends in the file actually loaded. */
        FileName = Module->FullDllName;
        for (Start = FileName.Length / sizeof(WCHAR); Start > 0; --Start)
        {
            if (FileName.Buffer[Start - 1] == L'\\')
                break;
        }
        FileName.Buffer += Start;
        FileName.Length -= Start * sizeof(WCHAR);
        FileName.MaximumLength = FileName.Length;
        KdNetHarvestUnicodeString(&FileName, Name, Capacity);
        return;
    }
}

static PCSTR
KdNetHarvestModuleName(VOID)
{
    static CHAR Name[32];

    if (Name[0] == ANSI_NULL)
        KdNetModuleFileName(Name, sizeof(Name));
    return Name[0] != ANSI_NULL ? Name : "none";
}

static VOID
KdNetHarvestStatus(VOID)
{
    KdNetHarvestPrintf("STATUS module=%s initialized=%u breakin=%u flags=0x%08lx",
                       KdNetHarvestModuleName(),
                       KdNet.Initialized,
                       KdNet.BreakInPending,
                       KdNet.HarvestFlags);
    KdNetHarvestPrintf("STATUS pci=%lu:%lu ven=%04x dev=%04x class=%02x/%02x/%02x",
                       KdNet.Device.Bus,
                       KdNet.Device.Slot,
                       KdNet.Device.VendorID,
                       KdNet.Device.DeviceID,
                       KdNet.Device.BaseClass,
                       KdNet.Device.SubClass,
                       KdNet.Device.ProgIf);
    KdNetHarvestPrintf("STATUS frames tx=%I64u rx=%I64u drop=%I64u commands=%lu responses=%lu",
                       KdNet.FramesSent,
                       KdNet.FramesReceived,
                       KdNet.FramesDropped,
                       KdNet.HarvestCommandsReceived,
                       KdNet.HarvestResponsesSent);
}

/* Named register and counter values from the module, six to a line.  Only
 * ReactOS modules answer; Microsoft's report STATUS_NOT_SUPPORTED. */
static VOID
KdNetHarvestModuleDiagnostics(VOID)
{
    static KDNET_ROS_DIAGNOSTICS Diagnostics;
    CHAR Line[KDNET_HARVEST_LINE_SIZE - 96];
    NTSTATUS Status;
    ULONG Index;
    size_t Used;

    if (!KdNet.ModuleReady || KdNet.Exports.KdDeviceControl == NULL)
        return;
    RtlZeroMemory(&Diagnostics, sizeof(Diagnostics));
    Status = KdNet.Exports.KdDeviceControl(KdNet.Hardware,
                                           KDNET_ROS_CTL_QUERY_DIAGNOSTICS,
                                           NULL, 0,
                                           &Diagnostics, sizeof(Diagnostics));
    if (!NT_SUCCESS(Status))
    {
        KdNetHarvestPrintf("NIC module diagnostics unavailable: 0x%08lx", Status);
        return;
    }

    Line[0] = ANSI_NULL;
    for (Index = 0; Index < Diagnostics.Count && Index < KDNET_ROS_DIAG_MAX_VALUES; ++Index)
    {
        Diagnostics.Values[Index].Name[KDNET_ROS_DIAG_NAME_LENGTH - 1] = ANSI_NULL;
        Used = strlen(Line);
        RtlStringCbPrintfA(Line + Used, sizeof(Line) - Used, " %s=%I64x",
                           Diagnostics.Values[Index].Name,
                           Diagnostics.Values[Index].Value);
        if ((Index % 6) == 5 || Index + 1 == Diagnostics.Count)
        {
            KdNetHarvestPrintf("NIC reg%s", Line);
            Line[0] = ANSI_NULL;
        }
    }
}

static VOID
KdNetHarvestNic(VOID)
{
    ULONG Index;

    KdNetHarvestPrintf("NIC module=%s mac=%02x:%02x:%02x:%02x:%02x:%02x dma_va=%p dma_pa=%08lx:%08lx dma_len=0x%lx",
                       KdNetHarvestModuleName(),
                       KdNet.TargetMac[0], KdNet.TargetMac[1],
                       KdNet.TargetMac[2], KdNet.TargetMac[3],
                       KdNet.TargetMac[4], KdNet.TargetMac[5],
                       KdNet.Device.Memory.VirtualAddress,
                       KdNet.Device.Memory.Start.HighPart,
                       KdNet.Device.Memory.Start.LowPart,
                       KdNet.Device.Memory.Length);
    for (Index = 0; Index < MAXIMUM_DEBUG_BARS; ++Index)
    {
        if (KdNet.Device.BaseAddress[Index].Valid)
        {
            KdNetHarvestPrintf("NIC bar=%lu type=%u address=%p length=0x%lx",
                               Index,
                               KdNet.Device.BaseAddress[Index].Type,
                               KdNet.Device.BaseAddress[Index].TranslatedAddress,
                               KdNet.Device.BaseAddress[Index].Length);
        }
    }

    KdNetHarvestModuleDiagnostics();
}

static VOID
KdNetHarvestLoader(VOID)
{
    PLOADER_PARAMETER_BLOCK LoaderBlock = KdNet.LoaderBlock;
    PLIST_ENTRY Entry;
    ULONG Count;
    CHAR Name[256];

    if (LoaderBlock == NULL)
    {
        KdNetHarvestPrintf("LOADER unavailable");
        return;
    }

    KdNetHarvestPrintf("LOADER block=%p registry=%p/0x%lx options=%s",
                       LoaderBlock,
                       LoaderBlock->RegistryBase,
                       LoaderBlock->RegistryLength,
                       LoaderBlock->LoadOptions != NULL ?
                           LoaderBlock->LoadOptions : "<null>");

    Count = 0;
    for (Entry = LoaderBlock->MemoryDescriptorListHead.Flink;
         Entry != &LoaderBlock->MemoryDescriptorListHead && Count < 256;
         Entry = Entry->Flink, ++Count)
    {
        PMEMORY_ALLOCATION_DESCRIPTOR Descriptor;

        Descriptor = CONTAINING_RECORD(Entry,
                                       MEMORY_ALLOCATION_DESCRIPTOR,
                                       ListEntry);
        KdNetHarvestPrintf("MEM index=%lu type=%u base_pfn=%I64x pages=%I64x end_pfn=%I64x",
                           Count,
                           Descriptor->MemoryType,
                           (ULONGLONG)Descriptor->BasePage,
                           (ULONGLONG)Descriptor->PageCount,
                           (ULONGLONG)(Descriptor->BasePage +
                                      Descriptor->PageCount));
    }
    KdNetHarvestPrintf("MEM count=%lu truncated=%u",
                       Count,
                       Entry != &LoaderBlock->MemoryDescriptorListHead);

    Count = 0;
    for (Entry = LoaderBlock->LoadOrderListHead.Flink;
         Entry != &LoaderBlock->LoadOrderListHead && Count < 256;
         Entry = Entry->Flink, ++Count)
    {
        PLDR_DATA_TABLE_ENTRY Module;

        Module = CONTAINING_RECORD(Entry,
                                   LDR_DATA_TABLE_ENTRY,
                                   InLoadOrderLinks);
        KdNetHarvestUnicodeString(&Module->BaseDllName, Name, sizeof(Name));
        KdNetHarvestPrintf("MODULE index=%lu base=%p size=0x%lx entry=%p timestamp=%08lx name=%s",
                           Count,
                           Module->DllBase,
                           Module->SizeOfImage,
                           Module->EntryPoint,
                           Module->TimeDateStamp,
                           Name);
    }
    KdNetHarvestPrintf("MODULE count=%lu truncated=%u",
                       Count,
                       Entry != &LoaderBlock->LoadOrderListHead);

    Count = 0;
    for (Entry = LoaderBlock->BootDriverListHead.Flink;
         Entry != &LoaderBlock->BootDriverListHead && Count < 256;
         Entry = Entry->Flink, ++Count)
    {
        PBOOT_DRIVER_LIST_ENTRY Driver;

        Driver = CONTAINING_RECORD(Entry, BOOT_DRIVER_LIST_ENTRY, Link);
        KdNetHarvestUnicodeString(&Driver->FilePath, Name, sizeof(Name));
        KdNetHarvestPrintf("BOOTDRIVER index=%lu ldr=%p path=%s",
                           Count,
                           Driver->LdrEntry,
                           Name);
    }
    KdNetHarvestPrintf("BOOTDRIVER count=%lu truncated=%u",
                       Count,
                       Entry != &LoaderBlock->BootDriverListHead);
}

static ULONG
KdNetHarvestReadPciConfig(_In_ ULONG Bus,
                          _In_ ULONG Device,
                          _In_ ULONG Function,
                          _Out_writes_bytes_(Length) PVOID Buffer,
                          _In_ ULONG Length)
{
#if defined(_M_IX86) || defined(_M_AMD64)
    PUCHAR Bytes = Buffer;
    ULONG Address, Offset, Value, CopyLength;

    if (Bus > 0xff || Device >= PCI_MAX_DEVICES ||
        Function >= PCI_MAX_FUNCTION || Length > 0x100)
    {
        return 0;
    }

    /*
     * The command runs while KD has frozen the other processors, so legacy
     * PCI mechanism 1 cannot race a HAL config-space transaction.  This path
     * remains usable at the initial debugger break, before the HAL has made
     * HalGetBusDataByOffset's PCI bus handlers available.
     */
    for (Offset = 0; Offset < Length; Offset += sizeof(ULONG))
    {
        Address = 0x80000000 | (Bus << 16) | (Device << 11) |
                  (Function << 8) | (Offset & 0xfc);
        WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xcf8, Address);
        Value = READ_PORT_ULONG((PULONG)(ULONG_PTR)0xcfc);
        CopyLength = min(sizeof(Value), Length - Offset);
        RtlCopyMemory(Bytes + Offset, &Value, CopyLength);
    }
    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xcf8, 0);
    return Length;
#else
    PCI_SLOT_NUMBER Slot;

    Slot.u.AsULONG = 0;
    Slot.u.bits.DeviceNumber = Device;
    Slot.u.bits.FunctionNumber = Function;
    return HalGetBusDataByOffset(PCIConfiguration,
                                 Bus,
                                 Slot.u.AsULONG,
                                 Buffer,
                                 0,
                                 Length);
#endif
}

static VOID
KdNetHarvestPci(_In_ BOOLEAN UsbOnly)
{
    UCHAR PendingBuses[256 / 8];
    PCI_COMMON_CONFIG Config;
    ULONG Bus, Device, Function, Length, Count = 0, Matched = 0;
    ULONG HeaderType;
    BOOLEAN Multifunction;
    PCSTR Record = UsbOnly ? "USB" : "PCI";

    RtlZeroMemory(PendingBuses, sizeof(PendingBuses));
    PendingBuses[0] = 1;

    for (Bus = 0; Bus <= PCI_MAX_BRIDGE_NUMBER; ++Bus)
    {
        if ((PendingBuses[Bus / 8] & (1 << (Bus % 8))) == 0)
            continue;

        for (Device = 0; Device < PCI_MAX_DEVICES; ++Device)
        {
            Multifunction = FALSE;
            for (Function = 0; Function < PCI_MAX_FUNCTION; ++Function)
            {
                if (Function != 0 && !Multifunction)
                    break;

                RtlZeroMemory(&Config, sizeof(Config));
                Length = KdNetHarvestReadPciConfig(Bus,
                                                   Device,
                                                   Function,
                                                   &Config,
                                                   PCI_COMMON_HDR_LENGTH);
                if (Length < sizeof(Config.VendorID) ||
                    Config.VendorID == PCI_INVALID_VENDORID)
                {
                    if (Function == 0)
                        break;
                    continue;
                }

                Multifunction = PCI_MULTIFUNCTION_DEVICE(&Config);
                HeaderType = PCI_CONFIGURATION_TYPE(&Config);
                ++Count;

                if (!UsbOnly ||
                    (Config.BaseClass == 0x0c && Config.SubClass == 0x03))
                {
                    ++Matched;
                    KdNetHarvestPrintf("%s bdf=%02lx:%02lx.%lu ven=%04x dev=%04x class=%02x/%02x/%02x rev=%02x cmd=%04x sts=%04x hdr=%02x",
                                       Record, Bus, Device, Function,
                                       Config.VendorID, Config.DeviceID,
                                       Config.BaseClass, Config.SubClass,
                                       Config.ProgIf, Config.RevisionID,
                                       Config.Command, Config.Status,
                                       Config.HeaderType);
                    if (HeaderType == PCI_DEVICE_TYPE)
                    {
                        KdNetHarvestPrintf("%s bdf=%02lx:%02lx.%lu bars=%08lx,%08lx,%08lx,%08lx,%08lx,%08lx irq=%u/%u subsys=%04x:%04x",
                                           Record, Bus, Device, Function,
                                           Config.u.type0.BaseAddresses[0],
                                           Config.u.type0.BaseAddresses[1],
                                           Config.u.type0.BaseAddresses[2],
                                           Config.u.type0.BaseAddresses[3],
                                           Config.u.type0.BaseAddresses[4],
                                           Config.u.type0.BaseAddresses[5],
                                           Config.u.type0.InterruptLine,
                                           Config.u.type0.InterruptPin,
                                           Config.u.type0.SubVendorID,
                                           Config.u.type0.SubSystemID);
                    }
                }

                if (HeaderType == PCI_BRIDGE_TYPE &&
                    Config.u.type1.SecondaryBus != 0 &&
                    Config.u.type1.SecondaryBus <=
                        Config.u.type1.SubordinateBus)
                {
                    PendingBuses[Config.u.type1.SecondaryBus / 8] |=
                        (UCHAR)(1 << (Config.u.type1.SecondaryBus % 8));
                }
            }
        }
    }
    KdNetHarvestPrintf("%s matched=%lu discovered=%lu", Record, Matched, Count);
}

static BOOLEAN
KdNetHarvestCommandEquals(_In_ PCSTR Command, _In_ PCSTR Expected)
{
    ULONG CommandLength = (ULONG)strlen(Command);
    return KdNetOptionTokenEquals(Command, CommandLength, Expected);
}

static VOID
KdNetHandleHarvestCommand(_In_reads_bytes_(Length) const UCHAR *Payload,
                          _In_ ULONG Length)
{
    CHAR Command[KDNET_HARVEST_COMMAND_SIZE];
    ULONG PrefixLength = sizeof(KDNET_HARVEST_PREFIX) - 1;

    if ((KdNet.HarvestFlags & KDNET_HARVEST_COMMANDS) == 0 ||
        Length <= PrefixLength ||
        Length - PrefixLength >= sizeof(Command) ||
        RtlCompareMemory(Payload,
                         KDNET_HARVEST_PREFIX,
                         PrefixLength) != PrefixLength)
    {
        return;
    }

    Length -= PrefixLength;
    RtlCopyMemory(Command, Payload + PrefixLength, Length);
    while (Length != 0 &&
           (Command[Length - 1] == '\r' || Command[Length - 1] == '\n' ||
            Command[Length - 1] == ' ' || Command[Length - 1] == '\t'))
    {
        --Length;
    }
    Command[Length] = ANSI_NULL;
    if (Length == 0)
        return;

    ++KdNet.HarvestCommandsReceived;
    KdNet.HarvestActiveId = ++KdNet.HarvestRequestId;
    KdNetHarvestPrintf("BEGIN command=%s", Command);

    if (KdNetHarvestCommandEquals(Command, "PING"))
        KdNetHarvestPrintf("PONG");
    else if (KdNetHarvestCommandEquals(Command, "HELP"))
        KdNetHarvestPrintf("HELP commands=PING,STATUS,NIC,PCI,USB,LOADER,ALL");
    else if (KdNetHarvestCommandEquals(Command, "STATUS"))
        KdNetHarvestStatus();
    else if (KdNetHarvestCommandEquals(Command, "NIC"))
        KdNetHarvestNic();
    else if (KdNetHarvestCommandEquals(Command, "PCI"))
        KdNetHarvestPci(FALSE);
    else if (KdNetHarvestCommandEquals(Command, "USB"))
        KdNetHarvestPci(TRUE);
    else if (KdNetHarvestCommandEquals(Command, "LOADER"))
        KdNetHarvestLoader();
    else if (KdNetHarvestCommandEquals(Command, "ALL"))
    {
        KdNetHarvestStatus();
        KdNetHarvestNic();
        KdNetHarvestPci(FALSE);
        KdNetHarvestPci(TRUE);
        KdNetHarvestLoader();
    }
    else
        KdNetHarvestPrintf("ERROR unknown command=%s", Command);

    KdNetHarvestPrintf("END command=%s", Command);
    KdNet.HarvestActiveId = 0;
}

static VOID
KdNetRunAutomaticHarvest(_In_ ULONG Flags, _In_ PCSTR Phase)
{
    Flags &= KdNet.HarvestFlags;
    if (Flags == 0)
        return;

    KdNet.HarvestActiveId = ++KdNet.HarvestRequestId;
    KdNetHarvestPrintf("BEGIN automatic=%s flags=0x%08lx", Phase, Flags);
    if (Flags & KDNET_HARVEST_STATUS)
        KdNetHarvestStatus();
    if (Flags & KDNET_HARVEST_NIC)
        KdNetHarvestNic();
    if (Flags & KDNET_HARVEST_PCI)
        KdNetHarvestPci(FALSE);
    if (Flags & KDNET_HARVEST_USB)
        KdNetHarvestPci(TRUE);
    if (Flags & KDNET_HARVEST_LOADER)
        KdNetHarvestLoader();
    KdNetHarvestPrintf("END automatic=%s", Phase);
    KdNet.HarvestActiveId = 0;
}

static VOID
KdNetResetReassembly(_In_ USHORT Identifier, _In_ ULONG Source)
{
    RtlZeroMemory(KdNet.ReassemblyMap, sizeof(KdNet.ReassemblyMap));
    KdNet.ReassemblyId = Identifier;
    KdNet.ReassemblySource = Source;
    KdNet.ReassemblyLength = 0;
    KdNet.ReassemblyActive = TRUE;
    KdNet.ReassemblyLastSeen = FALSE;
}

static VOID
KdNetMarkReassembly(_In_ ULONG Offset, _In_ ULONG Length)
{
    ULONG First = Offset / 8;
    ULONG Last = (Offset + Length + 7) / 8;
    ULONG Block;

    for (Block = First; Block < Last && Block < KDNET_REASSEMBLY_BLOCKS; ++Block)
        KdNet.ReassemblyMap[Block / 8] |= (UCHAR)(1 << (Block % 8));
}

static BOOLEAN
KdNetReassemblyComplete(VOID)
{
    ULONG Blocks, Block;

    if (!KdNet.ReassemblyActive || !KdNet.ReassemblyLastSeen)
        return FALSE;
    Blocks = (KdNet.ReassemblyLength + 7) / 8;
    for (Block = 0; Block < Blocks; ++Block)
    {
        if ((KdNet.ReassemblyMap[Block / 8] & (1 << (Block % 8))) == 0)
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN
KdNetExtractUdp(_In_reads_bytes_(DatagramLength) const UCHAR *Datagram,
                _In_ ULONG DatagramLength,
                _Out_writes_bytes_to_(Capacity, *PayloadLength) UCHAR *Payload,
                _In_ ULONG Capacity,
                _Out_ PULONG PayloadLength)
{
    ULONG UdpLength;
    USHORT SourcePort, DestinationPort;

    if (DatagramLength < KDNET_UDP_HEADER_SIZE)
        return FALSE;
    SourcePort = KdNetReadBe16(Datagram);
    DestinationPort = KdNetReadBe16(Datagram + 2);
    UdpLength = KdNetReadBe16(Datagram + 4);
    if (UdpLength < KDNET_UDP_HEADER_SIZE || UdpLength > DatagramLength)
    {
        return FALSE;
    }

    if (SourcePort == KDNET_DIAGNOSTIC_PORT &&
        DestinationPort == KDNET_DIAGNOSTIC_PORT)
    {
        KdNetHandleHarvestCommand(Datagram + KDNET_UDP_HEADER_SIZE,
                                  UdpLength - KDNET_UDP_HEADER_SIZE);
        return FALSE;
    }

    if (SourcePort != KdNet.Port || DestinationPort != KdNet.Port ||
        UdpLength - KDNET_UDP_HEADER_SIZE > Capacity || Payload == NULL)
    {
        return FALSE;
    }
    *PayloadLength = UdpLength - KDNET_UDP_HEADER_SIZE;
    RtlCopyMemory(Payload, Datagram + KDNET_UDP_HEADER_SIZE, *PayloadLength);
    return TRUE;
}

static BOOLEAN
KdNetHandleIpv4(_In_reads_bytes_(Length) const UCHAR *Frame,
                _In_ ULONG Length,
                _Out_writes_bytes_to_(Capacity, *PayloadLength) UCHAR *Payload,
                _In_ ULONG Capacity,
                _Out_ PULONG PayloadLength)
{
    const UCHAR *Ip, *Fragment;
    ULONG HeaderLength, TotalLength, FragmentLength, FragmentOffset;
    ULONG Source, Destination;
    USHORT Identifier, FragmentField;

    if (Length < KDNET_ETH_HEADER_SIZE + KDNET_IPV4_HEADER_SIZE)
        return FALSE;
    Ip = Frame + KDNET_ETH_HEADER_SIZE;
    if ((Ip[0] >> 4) != 4 || Ip[9] != IP_PROTOCOL_UDP)
        return FALSE;
    HeaderLength = (Ip[0] & 0xf) * 4;
    TotalLength = KdNetReadBe16(Ip + 2);
    if (HeaderLength < KDNET_IPV4_HEADER_SIZE || TotalLength < HeaderLength ||
        KDNET_ETH_HEADER_SIZE + TotalLength > Length ||
        KdNetIpChecksum(Ip, HeaderLength) != 0)
    {
        return FALSE;
    }
    Source = KdNetReadBe32(Ip + 12);
    Destination = KdNetReadBe32(Ip + 16);
    if (Source != KdNet.HostIp || Destination != KdNet.TargetIp)
        return FALSE;

    Identifier = KdNetReadBe16(Ip + 4);
    FragmentField = KdNetReadBe16(Ip + 6);
    FragmentOffset = (FragmentField & IP_FRAGMENT_OFFSET_MASK) * 8;
    FragmentLength = TotalLength - HeaderLength;
    Fragment = Ip + HeaderLength;

    if ((FragmentField & IP_FLAG_MORE_FRAGMENTS) != 0 &&
        (FragmentLength & 7) != 0)
    {
        return FALSE;
    }

    if (FragmentOffset == 0 &&
        (FragmentField & IP_FLAG_MORE_FRAGMENTS) == 0)
    {
        return KdNetExtractUdp(Fragment, FragmentLength,
                               Payload, Capacity, PayloadLength);
    }

    if (FragmentOffset + FragmentLength > KDNET_REASSEMBLY_CAPACITY)
        return FALSE;
    if (!KdNet.ReassemblyActive || KdNet.ReassemblyId != Identifier ||
        KdNet.ReassemblySource != Source)
    {
        KdNetResetReassembly(Identifier, Source);
    }

    RtlCopyMemory(KdNet.Reassembly + FragmentOffset, Fragment, FragmentLength);
    KdNetMarkReassembly(FragmentOffset, FragmentLength);
    if ((FragmentField & IP_FLAG_MORE_FRAGMENTS) == 0)
    {
        KdNet.ReassemblyLength = FragmentOffset + FragmentLength;
        KdNet.ReassemblyLastSeen = TRUE;
    }
    if (!KdNetReassemblyComplete())
        return FALSE;

    KdNet.ReassemblyActive = FALSE;
    return KdNetExtractUdp(KdNet.Reassembly, KdNet.ReassemblyLength,
                           Payload, Capacity, PayloadLength);
}

/*
 * Adapter sharing, part 1.
 *
 * The one rule that matters here: the OS-side poll never takes a frame that
 * belongs to the debugger.  An earlier version buffered such frames and replayed
 * them into KdNetPollDatagram, which looked like the careful thing to do and was
 * not - the debugger's protocol is a synchronous request/response over the wire,
 * so a side buffer feeds it stale packets ahead of live ones and desynchronises
 * the session.  Observed: the miniport registered and the debug link went dead
 * three hundred milliseconds later, while the machine itself carried on booting.
 *
 * Instead the OS poll peeks at each frame and, on finding one the debugger might
 * want, stops draining and leaves it in the ring with its descriptor unreleased.
 * The debugger's own poll then reads it straight from the hardware, in order,
 * exactly as if no one else had been looking.  The cost is head-of-line blocking
 * of OS traffic behind a debugger frame until the debugger next polls, which it
 * does constantly.  That is the correct way round: this whole feature is only
 * worth having if the debug channel stays trustworthy.
 */

/* Ceiling on how long a shared transmit may hold the machine at HIGH_LEVEL
 * waiting for a descriptor: 8 * KDNET_POLL_DELAY_US = 400 us. */
#define KDNET_SHARE_TX_POLLS 8

typedef struct _KDNET_SHARE_STATE
{
    PKDNET_SHARE_RECEIVE_CALLBACK Receive;
    PVOID Context;

    ULONGLONG OsFramesSent;
    ULONGLONG OsFramesReceived;
    ULONGLONG OsFramesDropped;
    ULONGLONG DebuggerFramesYielded;

    /* Frames handed over from the debugger's own poll rather than the OS poll.
     * Interlocked, because that path holds no lock (see below). */
    LONG OsFramesFromDebuggerPoll;
} KDNET_SHARE_STATE, *PKDNET_SHARE_STATE;

/*
 * The ring lock.
 *
 * Every descriptor-ring access holds this: the OS side through KdNetSharePoll
 * and KdNetShareTransmit, and the debugger side through KdNetPollDatagram and
 * KdNetHardwareSend.  Both sides drive the same rings, and a ring update is not
 * atomic - releasing a receive packet rewrites a descriptor and moves the
 * adapter's tail, and the module's own index moves separately.  Two processors interleaving that hand the
 * adapter a descriptor it still owns and reception stops for good.
 *
 * THE RULE THIS REPLACES WAS UNSOUND.  The lock used to be taken by the OS side
 * alone, justified as: "The OS side takes it at HIGH_LEVEL.  Raising to
 * HIGH_LEVEL masks the freeze IPI, so KeFreezeExecution cannot complete while a
 * processor is inside the critical section."  On x64 the freeze IPI is an NMI
 * (KiIpiSend -> HalSendNMI for IPI_FREEZE, ntoskrnl/ke/amd64/ipi.c), and no
 * IRQL masks an NMI, so the freeze lands mid-section whenever it feels like it.
 * The same reasoning also left the break-in poll - which runs constantly on a
 * live, unfrozen machine, see KdNetShareDeliverFromDebuggerPoll - racing the OS
 * poll with no lock at all.  Measured cost of getting this wrong: ASUS boot 66
 * (2026-08-27) announced a stop and then stopped servicing its packet loop,
 * which is unrecoverable without a power cycle.
 *
 * The asymmetry that IS real is about waiting, not about taking:
 *
 *   - The debugger side must never wait while the machine is frozen.  Every
 *     other processor is stopped, so a holder can never release, and waiting
 *     for it is exactly the wedge described above.  It steals the ring instead
 *     and bumps the generation to say so.
 *
 *   - The OS side must never wait either, so that it can never be the reason a
 *     break-in is delayed.  A failed acquire is a dropped frame, and the sender
 *     above us retransmits.
 *
 * A stolen section is a torn section: its owner was part way through a
 * descriptor update.  Every OS-side section therefore rechecks the generation
 * before it commits anything, and abandons the operation if it changed, rather
 * than releasing a descriptor that now belongs to somebody else.  See
 * KdNetRingStolen.
 *
 * The lock is recursive per processor: the debugger answers ARP inline, so it
 * sends from inside its own receive section.
 *
 * Nothing inside the critical section may print.  DbgPrint reaches KdSendPacket
 * and would re-enter the transport whose ring is being manipulated.
 */
#define KDNET_RING_NO_OWNER  (-1L)

/* How long the debugger spins for the ring on a LIVE machine before giving up.
 * The holder cannot spin any more - every OS-side section is now non-blocking -
 * so a section lasts microseconds and this is never reached in practice.  It
 * exists so that a corrupt owner field can cost a dropped packet instead of the
 * machine. */
#define KDNET_RING_LIVE_SPIN  100000

static volatile LONG KdNetRingOwner = KDNET_RING_NO_OWNER;
static volatile LONG KdNetRingDepth;
/*
 * Which SIDE the current owner is, debugger or OS.  The owner processor number
 * alone is not an identity: the freeze IPI is an NMI, so it can land on a
 * processor already inside its own OS-side section, and the debugger then runs
 * on that very processor.  Read as recursion, that would let the interrupted
 * section resume and commit a half-written descriptor update - the exact
 * corruption this lock exists to prevent.
 *
 * This field records the side; it does NOT by itself decide recursion-vs-theft.
 * Sides differ perfectly legitimately during nesting (KdNetShareTransmit holds
 * as OS and calls KdNetHardwareSend, which asks as debugger), so the test that
 * matters is this field ANDed with KdNetDebuggerFrozenDepth - see
 * KdNetRingAcquireInternal.
 */
static volatile LONG KdNetRingOwnerIsDebugger;
static volatile LONG KdNetRingGeneration;

/*
 * Non-zero while the debugger owns the machine.  kd64 calls KdSave once it has
 * frozen every other processor and KdRestore just before it thaws them, so this
 * is exactly the window in which a lock holder can never make progress.  It is
 * a counter because KdReportProcessorChange nests a second save/restore pair
 * inside the KdEnterDebugger pair.
 */
static volatile LONG KdNetDebuggerFrozenDepth;

static BOOLEAN
KdNetRingAcquireInternal(_In_ BOOLEAN Debugger,
                         _In_ ULONG SpinLimit,
                         _Out_ PKIRQL OldIrql,
                         _Out_ PLONG Generation)
{
    LONG Self;
    ULONG Spin = 0;

    KeRaiseIrql(HIGH_LEVEL, OldIrql);
    Self = KdNetCurrentProcessor();

    /*
     * Already ours.  Two very different things look like this, and the SIDE OF
     * THE REQUESTER DOES NOT TELL THEM APART - getting that wrong killed every
     * OS transmit on boot 69:
     *
     *  - A genuine nested acquire, where the sides legitimately differ.
     *    KdNetShareTransmit holds the ring as the OS side and then calls
     *    KdNetHardwareSend, which asks as the debugger side; the debugger
     *    likewise answers ARP from inside its own receive.  Both must pass
     *    straight through.  Requiring the sides to match instead makes the CAS
     *    below unsatisfiable, so KdNetShareTransmit spins out and fails on
     *    EVERY frame: reception keeps working, transmission stops dead, and
     *    the box has no OS network at all.
     *
     *  - The freeze IPI - an NMI - landing on a processor already inside its
     *    own section.  That is not recursion: the interrupted section is half
     *    way through a descriptor update and must be made to abandon it.
     *
     * What separates them is not who is asking but WHERE WE ARE.  The debugger
     * only runs inside a frozen window, and KdSave has already raised
     * KdNetDebuggerFrozenDepth by the time it touches the ring.  So a debugger
     * request, inside a frozen window, against a section the OS side owns is
     * the NMI case and must steal; everything else is ordinary recursion.
     */
    if (KdNetRingOwner == Self)
    {
        if (Debugger &&
            (KdNetDebuggerFrozenDepth != 0) &&
            (KdNetRingOwnerIsDebugger == 0))
        {
            /* We ARE the NMI that interrupted this processor's OS-side
             * section.  Publish the theft before touching anything, so the
             * victim abandons its half-written update when it thaws.  The
             * owner is already us; only the generation, depth and side move. */
            InterlockedIncrement(&KdNetRingGeneration);
            KdNetRingDepth = 1;
            InterlockedExchange(&KdNetRingOwnerIsDebugger, 1);
            *Generation = KdNetRingGeneration;
            return TRUE;
        }

        ++KdNetRingDepth;
        *Generation = KdNetRingGeneration;
        return TRUE;
    }

    for (;;)
    {
        if (InterlockedCompareExchange(&KdNetRingOwner,
                                       Self,
                                       KDNET_RING_NO_OWNER) == KDNET_RING_NO_OWNER)
        {
            break;
        }

        if (Debugger && (KdNetDebuggerFrozenDepth != 0))
        {
            /* The holder is frozen and will never release.  Take the ring and
             * publish the theft before we touch anything, so that the victim
             * sees it the moment it thaws. */
            InterlockedIncrement(&KdNetRingGeneration);
            InterlockedExchange(&KdNetRingOwner, Self);
            break;
        }

        if (Spin >= SpinLimit)
        {
            KeLowerIrql(*OldIrql);
            return FALSE;
        }
        ++Spin;
        YieldProcessor();
    }

    KdNetRingDepth = 1;
    InterlockedExchange(&KdNetRingOwnerIsDebugger, (LONG)(Debugger ? 1 : 0));
    *Generation = KdNetRingGeneration;
    return TRUE;
}

/* Debugger side: steals from a frozen holder, waits briefly for a live one. */
static BOOLEAN
KdNetRingAcquireDebugger(_Out_ PKIRQL OldIrql, _Out_ PLONG Generation)
{
    return KdNetRingAcquireInternal(TRUE, KDNET_RING_LIVE_SPIN, OldIrql, Generation);
}

/* OS data path: one attempt, and a miss is a dropped frame. */
static BOOLEAN
KdNetRingTryAcquire(_Out_ PKIRQL OldIrql, _Out_ PLONG Generation)
{
    KIRQL HighIrql;

    /* A freeze waits until the section is over (KdNetShareLeave). The module
     * may be half way through its own ring indexes, which nobody can repair
     * after a theft: the adapter then stops for good. */
    KeRaiseIrql(HIGH_LEVEL, OldIrql);
    KdNetDeferFreeze();
    if (KdNetRingAcquireInternal(FALSE, 0, &HighIrql, Generation))
        return TRUE;
    KdNetAllowFreeze();
    KeLowerIrql(*OldIrql);
    return FALSE;
}

static VOID
KdNetRingRelease(_In_ KIRQL OldIrql, _In_ LONG Generation)
{
    LONG Self = KdNetCurrentProcessor();

    /* If the ring was stolen from us while we were frozen inside the section it
     * belongs to whoever took it, and its depth is theirs too: touch neither. */
    if ((KdNetRingOwner == Self) && (KdNetRingGeneration == Generation))
    {
        if (--KdNetRingDepth == 0)
            InterlockedExchange(&KdNetRingOwner, KDNET_RING_NO_OWNER);
    }
    KeLowerIrql(OldIrql);
}

/* Did the debugger take the ring away from us while we were frozen inside the
 * section?  If so nothing we were part way through may be committed. */
static BOOLEAN
KdNetRingStolen(_In_ LONG Generation)
{
    return (BOOLEAN)(KdNetRingGeneration != Generation);
}

/*
 * Registration and teardown, which guard Share->Receive rather than a ring.
 * They run at PASSIVE_LEVEL from miniport init and halt, never from a frozen
 * machine, so waiting here is safe and there is no caller to hand a failure to.
 */
static VOID
KdNetShareEnter(_Out_ PKIRQL OldIrql, _Out_ PLONG Generation)
{
    while (!KdNetRingTryAcquire(OldIrql, Generation))
        YieldProcessor();
}

static VOID
KdNetShareLeave(_In_ KIRQL OldIrql, _In_ LONG Generation)
{
    KdNetRingRelease(HIGH_LEVEL, Generation);
    KdNetAllowFreeze();
    KeLowerIrql(OldIrql);
}

static BOOLEAN
KdNetShareIsDebuggerFrame(_In_reads_bytes_(Length) const UCHAR *Frame,
                          _In_ ULONG Length);

/*
 * Hand the OS a frame the debugger does not want, from the debugger's own poll.
 *
 * This poll used to drop such frames, on the stated reasoning that it "only
 * ever runs with the machine frozen, where there is no one to deliver them to".
 * That reasoning is wrong, and the sharing feature does not work without this
 * function.  The break-in poll - KdNetReceiveExpected with
 * PACKET_TYPE_KD_POLL_BREAKIN - runs on a live, unfrozen machine and runs
 * constantly, so both polls compete for the same ring and the debugger's wins
 * nearly every time.  Measured before this fix: ten broadcast ARP requests for
 * the target's address produced ten releases here and not one indication to the
 * OS, so the guest answered nothing and inbound traffic was dead.
 *
 * The caller holds the ring lock, so this runs at HIGH_LEVEL with the receive
 * descriptor pinned.  The callback is safe under that: it claims a receive slot
 * with a single interlocked compare-exchange and copies into non-paged memory -
 * no allocation, no blocking, no re-entry into the transport, and no printing.
 *
 * It used to take no lock at all, on the reasoning that it "only ever runs with
 * the machine frozen".  It does not - the break-in poll below runs constantly on
 * a live machine - and that is one half of the race the ring lock now closes.
 */
static volatile LONG KdNetShareCallbackDepth;

static VOID
KdNetShareDeliverFromDebuggerPoll(_In_reads_bytes_(Length) const UCHAR *Frame,
                                  _In_ ULONG Length)
{
    PKDNET_SHARE_STATE Share = KdNet.Share;
    PKDNET_SHARE_RECEIVE_CALLBACK Receive;
    PVOID Context;

    if (Share == NULL)
        return;
    if (Length < KDNET_ETH_HEADER_SIZE)
        return;

    /* Raised before the callback pointer is read, so that a deregistration
     * which clears it can tell whether this path is still inside the callback.
     * See KdNetShareDeregister for the other half. */
    InterlockedIncrement(&KdNetShareCallbackDepth);

    Receive = Share->Receive;
    if (Receive != NULL)
    {
        /* A deregistration racing us can clear Context between these two
         * reads, so the callback may be handed a NULL context.  That is
         * defined: the miniport's callback returns immediately on one. */
        Context = Share->Context;
        Receive(Context, Frame, Length);
        InterlockedIncrement(&Share->OsFramesFromDebuggerPoll);
    }

    InterlockedDecrement(&KdNetShareCallbackDepth);
}

static BOOLEAN
KdNetPollDatagram(_Out_writes_bytes_to_(Capacity, *PayloadLength) UCHAR *Payload,
                  _In_ ULONG Capacity,
                  _Out_ PULONG PayloadLength,
                  _In_ ULONG PollCount)
{
    const UCHAR *Frame;
    ULONG Length, Poll;
    USHORT EtherType;
    BOOLEAN Received;
    KIRQL OldIrql;
    LONG Generation;

    /* No special case for adapter sharing: the OS-side poll leaves anything
     * that might be ours in the ring, so the hardware is still the one and only
     * source of debugger frames, and they arrive here in wire order.
     *
     * The ring lock has to span receive .. release, because Frame points into
     * the descriptor's buffer and stays valid only until it is released.  On a
     * frozen machine this steals the ring from a frozen holder rather than
     * waiting for it; on a live one - the break-in poll, which runs constantly -
     * it is the exclusion that used to be missing entirely.
     *
     * It is taken per frame rather than around the whole loop on purpose.  This
     * loop is also the wait for an acknowledgement, so holding across the stall
     * below would lock the OS out of the adapter for a whole round trip on
     * every debug print - and for the full timeout whenever the host is gone. */
    for (Poll = 0; Poll < PollCount; ++Poll)
    {
        if (!KdNetRingAcquireDebugger(&OldIrql, &Generation))
            return FALSE;

        if (!KdNetHardwareReceive(&Frame, &Length))
        {
            KdNetRingRelease(OldIrql, Generation);
            KeStallExecutionProcessor(KDNET_POLL_DELAY_US);
            continue;
        }

        Received = FALSE;
        if (Length >= KDNET_ETH_HEADER_SIZE)
        {
            EtherType = KdNetReadBe16(Frame + 12);
            if (EtherType == ETHERTYPE_ARP)
                KdNetHandleArp(Frame, Length);
            else if (EtherType == ETHERTYPE_IPV4 && Payload != NULL)
                Received = KdNetHandleIpv4(Frame, Length, Payload,
                                           Capacity, PayloadLength);

            /* Not the debugger's, and about to be released: this is the OS's
             * last chance to see it.  Classified rather than inferred from
             * !Received, so that a debugger frame this poll could not use -
             * a malformed datagram, or any frame at all when Payload is NULL -
             * is still never duplicated into the OS.
             *
             * ARP is the exception: it is shared state, not a message.  The OS
             * on this adapter has the same addresses to resolve - the debug
             * host is often its gateway too - and if the answers about it were
             * kept from it, it could never reach that host at all. */
            if (EtherType == ETHERTYPE_ARP ||
                (!Received && !KdNetShareIsDebuggerFrame(Frame, Length)))
            {
                KdNetShareDeliverFromDebuggerPoll(Frame, Length);
            }
        }
        KdNetHardwareReleaseReceive();
        KdNetRingRelease(OldIrql, Generation);
        if (Received)
            return TRUE;
    }
    return FALSE;
}

/*
 * Adapter sharing, part 2: frame ownership and the exported interface.
 *
 * Note the asymmetry in what the two sides do with a frame that is not theirs.
 * The OS-side poll leaves debugger frames untouched in the ring, because the
 * debugger is free to be idle and must not lose a break-in - and because only
 * the hardware can preserve their order.  The debugger's own poll hands OS
 * frames over rather than dropping them, through
 * KdNetShareDeliverFromDebuggerPoll: it does NOT "only ever run with the machine
 * frozen", it also runs as the break-in poll on a live machine, and dropping
 * there is what used to make inbound traffic disappear.
 *
 * "Might be the debugger's" is deliberately generous.  Guessing wrong towards
 * the debugger costs one deferred OS frame; guessing wrong the other way costs
 * a lost debugger packet, which is the failure this whole design exists to
 * avoid.
 */
static BOOLEAN
KdNetShareIsDebuggerFrame(_In_reads_bytes_(Length) const UCHAR *Frame,
                          _In_ ULONG Length)
{
    const UCHAR *Ip, *Arp;
    USHORT EtherType;

    if (Length < KDNET_ETH_HEADER_SIZE)
        return FALSE;
    EtherType = KdNetReadBe16(Frame + 12);

    if (EtherType == ETHERTYPE_ARP)
    {
        /* ARP about either end of the debug conversation is the debugger's:
         * it is how the host MAC gets resolved when /HOSTMAC is not given, and
         * how the host finds us.  Any other ARP is the OS's business. */
        if (Length < KDNET_ETH_HEADER_SIZE + 28)
            return FALSE;
        Arp = Frame + KDNET_ETH_HEADER_SIZE;
        if (KdNetReadBe16(Arp) != ARP_HARDWARE_ETHERNET ||
            KdNetReadBe16(Arp + 2) != ETHERTYPE_IPV4 ||
            Arp[4] != IEEE_802_ADDR_LENGTH || Arp[5] != 4)
        {
            return FALSE;
        }
        return (BOOLEAN)(KdNetReadBe32(Arp + 14) == KdNet.HostIp ||
                         KdNetReadBe32(Arp + 24) == KdNet.TargetIp);
    }

    if (EtherType != ETHERTYPE_IPV4 ||
        Length < KDNET_ETH_HEADER_SIZE + KDNET_IPV4_HEADER_SIZE)
    {
        return FALSE;
    }

    Ip = Frame + KDNET_ETH_HEADER_SIZE;
    if ((Ip[0] >> 4) != 4 || Ip[9] != IP_PROTOCOL_UDP)
        return FALSE;
    if ((ULONG)((Ip[0] & 0xf) * 4) < KDNET_IPV4_HEADER_SIZE)
        return FALSE;

    /* Exactly the address pair KdNetHandleIpv4 accepts, and deliberately not a
     * port test: a non-initial IP fragment carries no UDP header, and those
     * fragments still belong to the debugger's reassembly. */
    return (BOOLEAN)(KdNetReadBe32(Ip + 12) == KdNet.HostIp &&
                     KdNetReadBe32(Ip + 16) == KdNet.TargetIp);
}

NTSTATUS
NTAPI
KdNetShareRegister(_In_ PKDNET_SHARE_REGISTRATION Registration)
{
    PKDNET_SHARE_STATE Share;
    KIRQL OldIrql;
    LONG Generation;

    if (Registration == NULL ||
        Registration->Version != KDNET_SHARE_INTERFACE_VERSION ||
        Registration->Receive == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!KdNet.ShareEnabled)
        return STATUS_NOT_SUPPORTED;
    if (!KdNet.Initialized || !KdNet.ModuleReady)
        return STATUS_DEVICE_NOT_READY;

    if (KdNet.Share == NULL)
    {
        Share = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Share), 'ShdK');
        if (Share == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;
        RtlZeroMemory(Share, sizeof(*Share));

        if (InterlockedCompareExchangePointer((PVOID volatile *)&KdNet.Share,
                                              Share, NULL) != NULL)
        {
            /* Another registration published first; ours is surplus. */
            ExFreePoolWithTag(Share, 'ShdK');
        }
    }

    /* The state block itself is never freed, for the whole life of the boot.
     * KdNetPollDatagram reads it from a bugcheck path with no lock and no way
     * to be told the memory went away, and a few kilobytes retained is a far
     * better trade than a use-after-free inside the debugger. */
    KdNetShareEnter(&OldIrql, &Generation);
    if (KdNet.Share->Receive != NULL)
    {
        KdNetShareLeave(OldIrql, Generation);
        return STATUS_DEVICE_BUSY;
    }
    KdNet.Share->Context = Registration->Context;
    KdNet.Share->Receive = Registration->Receive;
    KdNetShareLeave(OldIrql, Generation);

    return STATUS_SUCCESS;
}

VOID
NTAPI
KdNetShareDeregister(VOID)
{
    KIRQL OldIrql;
    LONG Generation;

    if (KdNet.Share == NULL)
        return;

    /* The callback is only ever invoked with this lock held, so once we have
     * held it and cleared the pointer, no invocation is in progress and none
     * can begin.  That is the guarantee the caller frees its context on. */
    KdNetShareEnter(&OldIrql, &Generation);
    KdNet.Share->Receive = NULL;
    KdNet.Share->Context = NULL;
    KdNetShareLeave(OldIrql, Generation);

    /* The lock alone is no longer proof of quiescence.  The debugger's poll
     * also invokes the callback and deliberately takes no lock, so wait for
     * that path to drain as well before the caller frees its context.
     *
     * This terminates: the callback is a slot claim and a copy, and the only
     * way to be inside it is to be running, which a processor frozen in the
     * debugger is not - and while any processor is frozen, this one is too. */
    while (InterlockedCompareExchange(&KdNetShareCallbackDepth, 0, 0) != 0)
        YieldProcessor();
}

NTSTATUS
NTAPI
KdNetShareQuery(_Out_ PKDNET_SHARE_INFO Info)
{
    if (Info == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!KdNet.ShareEnabled)
        return STATUS_NOT_SUPPORTED;
    if (!KdNet.Initialized || !KdNet.ModuleReady)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->Version = KDNET_SHARE_INTERFACE_VERSION;
    RtlCopyMemory(Info->MacAddress, KdNet.TargetMac, IEEE_802_ADDR_LENGTH);
    Info->DebuggerHostIp = KdNet.HostIp;
    Info->DebuggerTargetIp = KdNet.TargetIp;
    Info->DebuggerPort = KdNet.Port;
    Info->LinkSpeedMbps = KdNet.Shared.LinkSpeed != 0 ? KdNet.Shared.LinkSpeed : 1000;
    return STATUS_SUCCESS;
}

/* See sdk/include/reactos/kdnetshare.h - lock-free by design. */
NTSTATUS
NTAPI
KdNetShareRingStats(_Out_ PKDNET_SHARE_RING_STATS Stats)
{
    if (Stats == NULL)
        return STATUS_INVALID_PARAMETER;
    if (!KdNet.ShareEnabled)
        return STATUS_NOT_SUPPORTED;
    if (!KdNet.Initialized || !KdNet.ModuleReady)
        return STATUS_DEVICE_NOT_READY;

    RtlZeroMemory(Stats, sizeof(*Stats));
    Stats->Version = KDNET_SHARE_INTERFACE_VERSION;

    if (KdNet.Exports.KdDeviceControl != NULL)
    {
        KDNET_ROS_RING_STATE State;

        RtlZeroMemory(&State, sizeof(State));
        if (NT_SUCCESS(KdNet.Exports.KdDeviceControl(KdNet.Hardware,
                                                     KDNET_ROS_CTL_QUERY_RING_STATE,
                                                     NULL, 0,
                                                     &State, sizeof(State))))
        {
            Stats->RxConsumer = State.RxConsumer;
            Stats->RxDescCount = State.RxDescCount;
            Stats->RxOwnedByNic = State.RxOwnedByNic;
            Stats->TxProducer = State.TxProducer;
            Stats->TxDescCount = State.TxDescCount;
            Stats->TxOwnedByNic = State.TxOwnedByNic;
            Stats->NicCommand = State.NicCommand;
            Stats->NicIntrStatus = State.NicIntrStatus;
            Stats->NicRxConfig = State.NicRxConfig;
            Stats->NicIntrLatch = State.NicIntrLatch;
            Stats->RxOverflows = State.RxOverflows;
            Stats->RxReenables = State.RxReenables;
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdNetShareTransmit(_In_reads_bytes_(Length) const UCHAR *Frame,
                   _In_ ULONG Length)
{
    KIRQL OldIrql;
    LONG Generation;
    BOOLEAN Sent;
    ULONG Poll, Handle;

    if (KdNet.Share == NULL || !KdNet.Initialized)
        return STATUS_DEVICE_NOT_READY;
    if (Frame == NULL || Length < KDNET_ETH_HEADER_SIZE ||
        Length > KDNET_FRAME_CAPACITY)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* One attempt only.  If the debugger has the ring we drop the frame and let
     * the sender above us retransmit; waiting here at HIGH_LEVEL is what would
     * hold off a break-in. */
    if (!KdNetRingTryAcquire(&OldIrql, &Generation))
    {
        ++KdNet.Share->OsFramesDropped;
        return STATUS_DEVICE_BUSY;
    }

    KdNetHardwareFlushReservedTx();

    /* Bound the wait to something an OS data path can afford at HIGH_LEVEL,
     * and report a full ring as a drop rather than spinning on it.  The
     * sender above us retransmits; the debugger cannot afford for us to hold
     * the machine while we wait.  The stall is a window in which the freeze
     * NMI can land and the debugger can take the ring, so recheck before
     * every reservation. */
    for (Poll = 0; ; ++Poll)
    {
        if (KdNetRingStolen(Generation))
        {
            KdNetShareLeave(OldIrql, Generation);
            return STATUS_DEVICE_BUSY;
        }
        if (KdNetHardwareReserveTx(&Handle, 1))
            break;
        if (Poll + 1 >= KDNET_SHARE_TX_POLLS)
        {
            ++KdNet.Share->OsFramesDropped;
            KdNetShareLeave(OldIrql, Generation);
            return STATUS_DEVICE_BUSY;
        }
        KeStallExecutionProcessor(KDNET_POLL_DELAY_US);
    }

    /* From here to the send, a debugger stop finds this packet reserved and
     * flushes it (KdNetHardwareFlushReservedTx) before its own.  If the ring
     * was taken meanwhile it is no longer ours to touch: the reservation is
     * left for whoever holds the ring next.  (The two instructions between
     * the reservation and its record remain a window; a stop there leaves the
     * debugger's sends queued behind one packet until the OS side resumes.) */
    KdNet.TxReservedHandle = Handle;
    KdNet.TxReserved = TRUE;
    if (KdNetRingStolen(Generation))
    {
        ++KdNet.Share->OsFramesDropped;
        KdNetShareLeave(OldIrql, Generation);
        return STATUS_DEVICE_BUSY;
    }
    KdNet.TxReserved = FALSE;
    Sent = KdNetHardwareCommitTx(Handle, Frame, Length, TRUE);
    if (Sent)
    {
        ++KdNet.Share->OsFramesSent;
        ++KdNet.FramesSent;
    }
    else
    {
        ++KdNet.Share->OsFramesDropped;
        ++KdNet.FramesDropped;
    }
    KdNetShareLeave(OldIrql, Generation);

    return Sent ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

ULONG
NTAPI
KdNetSharePoll(_In_ ULONG MaxFrames)
{
    PKDNET_SHARE_STATE Share = KdNet.Share;
    const UCHAR *Frame;
    ULONG Length, Polled = 0, Delivered = 0;
    KIRQL OldIrql;
    LONG Generation;

    if (Share == NULL || !KdNet.Initialized || Share->Receive == NULL)
        return 0;

    /* One attempt: see KdNetShareTransmit. */
    if (!KdNetRingTryAcquire(&OldIrql, &Generation))
        return 0;

    while (Polled < MaxFrames && Share->Receive != NULL)
    {
        /* The freeze NMI can land anywhere in this loop and the debugger can
         * take the ring from under us.  Stop before touching a descriptor that
         * is no longer ours - releasing one the debugger has already advanced
         * past is how RDT ends up behind the adapter's head, which stops
         * reception permanently. */
        if (KdNetRingStolen(Generation))
            break;

        if (!KdNetHardwareReceive(&Frame, &Length))
            break;
        ++Polled;

        /* The debugger's.  Stop here and leave the descriptor unreleased, so
         * the frame is still sitting at the head of the ring when the debugger
         * next polls - in wire order, untouched, and not decoded by anyone
         * else.  Everything behind it waits, which is the intended priority. */
        if (KdNetShareIsDebuggerFrame(Frame, Length))
        {
            ++Share->DebuggerFramesYielded;
            break;
        }

        if (Length >= KDNET_ETH_HEADER_SIZE)
        {
            Share->Receive(Share->Context, Frame, Length);
            ++Delivered;
        }

        /* Indicating to the OS above is not instantaneous, so recheck before
         * the release commits an index. */
        if (KdNetRingStolen(Generation))
            break;

        KdNetHardwareReleaseReceive();
    }
    Share->OsFramesReceived += Delivered;
    KdNetShareLeave(OldIrql, Generation);

    return Delivered;
}

static VOID
KdNetGenerateClientKey(VOID)
{
    LARGE_INTEGER Counter, Frequency;
    ULONGLONG State;
    ULONG Index;

    Counter = KeQueryPerformanceCounter(&Frequency);
    State = (ULONGLONG)Counter.QuadPart ^ (ULONGLONG)Frequency.QuadPart ^
            (ULONGLONG)(ULONG_PTR)&KdNet;
    for (Index = 0; Index < IEEE_802_ADDR_LENGTH; ++Index)
        State ^= (ULONGLONG)KdNet.TargetMac[Index] << (Index * 8);

    for (Index = 0; Index < KDNET_CLIENT_KEY_SIZE; ++Index)
    {
        State ^= State << 13;
        State ^= State >> 7;
        State ^= State << 17;
        State += __rdtsc();
        KdNet.ClientKey[Index] = (UCHAR)(State >> ((Index & 7) * 8));
    }
}

static NTSTATUS
KdNetConfigureOptions(_In_opt_ const CHAR *Options)
{
    const CHAR *Value;
    CHAR Key[128];
    ULONG Port;
    KDNET_STATUS Status;

    KdNet.HostIp = 0xc0a8fa01;   /* 192.168.250.1 */
    KdNet.TargetIp = 0xc0a8fa02; /* 192.168.250.2 */
    KdNet.Port = 50000;

    Value = KdNetFindOption(Options, "HOSTIP");
    if (Value != NULL && !KdNetParseIpv4(Value, &KdNet.HostIp))
        return STATUS_INVALID_PARAMETER;
    Value = KdNetFindOption(Options, "TARGETIP");
    if (Value != NULL && !KdNetParseIpv4(Value, &KdNet.TargetIp))
        return STATUS_INVALID_PARAMETER;
    Value = KdNetFindOption(Options, "PORT");
    if (Value != NULL)
    {
        if (!KdNetParseUnsigned(Value, &Port) || Port == 0 || Port > 65535)
            return STATUS_INVALID_PARAMETER;
        KdNet.Port = (USHORT)Port;
    }
    Value = KdNetFindOption(Options, "HOSTMAC");
    if (Value != NULL)
    {
        if (!KdNetParseMac(Value, KdNet.HostMac))
            return STATUS_INVALID_PARAMETER;
        KdNet.HostMacValid = TRUE;
    }
    KdNet.ShareEnabled = KdNetHasFlag(Options, "KDNETSHARE");
    Value = KdNetFindOption(Options, "KDNET-HARVEST");
    if (Value != NULL && !KdNetParseHarvestFlags(Value, &KdNet.HarvestFlags))
        return STATUS_INVALID_PARAMETER;
    Value = KdNetFindOption(Options, "KEY");
    if (Value == NULL || !KdNetCopyOption(Value, Key, sizeof(Key)))
        return STATUS_INVALID_PARAMETER;
    Status = KdNetInitializeCryptoContext(&KdNet.Crypto, Key);
    RtlSecureZeroMemory(Key, sizeof(Key));
    if (Status != KdNetStatusSuccess)
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

/*
 * Find the first Ethernet controller by PCI class.  Only used when FreeLoader
 * did not record the debug device it chose; it scans in the same order.
 */
static BOOLEAN
KdNetFindEthernetController(_Out_ PULONG BusNumber, _Out_ PPCI_SLOT_NUMBER Slot)
{
    ULONG Bus, Device, Function;
    UCHAR Header[0x10];

    for (Bus = 0; Bus < 0x100; ++Bus)
    {
        for (Device = 0; Device < PCI_MAX_DEVICES; ++Device)
        {
            for (Function = 0; Function < PCI_MAX_FUNCTION; ++Function)
            {
                Slot->u.AsULONG = 0;
                Slot->u.bits.DeviceNumber = Device;
                Slot->u.bits.FunctionNumber = Function;
                if (KdNetPciConfigAccess(Bus, Slot->u.AsULONG, Header, 0,
                                         sizeof(Header), FALSE) != sizeof(Header) ||
                    (Header[0] == 0xff && Header[1] == 0xff))
                {
                    if (Function == 0)
                        break;
                    continue;
                }
                if (Header[0x0b] == PCI_CLASS_NETWORK_CTLR &&
                    Header[0x0a] == PCI_SUBCLASS_NET_ETHERNET_CTLR)
                {
                    *BusNumber = Bus;
                    return TRUE;
                }
                if (Function == 0 && (Header[0x0e] & PCI_MULTIFUNCTION) == 0)
                    break;
            }
        }
    }
    return FALSE;
}

/*
 * Identify the debug device before the module sees it: a module sizes its
 * hardware context from the device descriptor.  FreeLoader records the device
 * whose vendor picked the module in the loader block, as winload does.
 */
static NTSTATUS
KdNetDescribeDebugDevice(_In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    PCI_SLOT_NUMBER Slot;
    ULONG Bus;
    UCHAR Header[0x10];
    BOOLEAN Found = FALSE;

    RtlZeroMemory(&KdNet.Device, sizeof(KdNet.Device));

#if (NTDDI_VERSION >= NTDDI_WINBLUE)
    if (LoaderBlock->Extension != NULL &&
        LoaderBlock->Extension->Size >=
            RTL_SIZEOF_THROUGH_FIELD(LOADER_PARAMETER_EXTENSION, KdDebugDevice) &&
        LoaderBlock->Extension->KdDebugDevice != NULL)
    {
        Bus = LoaderBlock->Extension->KdDebugDevice->Bus;
        Slot.u.AsULONG = LoaderBlock->Extension->KdDebugDevice->Slot;
        Found = TRUE;
        KdNetTrace("debug device selected by the boot loader");
    }
#endif
    if (!Found)
    {
        if (!KdNetFindEthernetController(&Bus, &Slot))
            return STATUS_DEVICE_DOES_NOT_EXIST;
        KdNetTrace("debug device is the first Ethernet controller");
    }

    if (KdNetPciConfigAccess(Bus, Slot.u.AsULONG, Header, 0, sizeof(Header),
                             FALSE) != sizeof(Header) ||
        (Header[0] == 0xff && Header[1] == 0xff))
    {
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    KdNet.Device.Bus = Bus;
    KdNet.Device.Slot = Slot.u.AsULONG;
    KdNet.Device.VendorID = Header[0] | (Header[1] << 8);
    KdNet.Device.DeviceID = Header[2] | (Header[3] << 8);
    KdNet.Device.ProgIf = Header[0x09];
    KdNet.Device.SubClass = Header[0x0a];
    KdNet.Device.BaseClass = Header[0x0b];
    KdNet.Device.NameSpace = KdNameSpacePCI;
    KdNet.Device.TransportType = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS
KdNetInitializeHardware(_In_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    NTSTATUS Status;
    CHAR Name[32];
    CHAR Buffer[160];
    ULONG Length;

    Status = KdNetDescribeDebugDevice(LoaderBlock);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("no debug network device", Status);
        return Status;
    }

    KdNetModuleFileName(Name, sizeof(Name));
    if (NT_SUCCESS(RtlStringCbPrintfA(
            Buffer, sizeof(Buffer),
            "debug device PCI %lu:%lu.%lu %04x:%04x class %02x/%02x, module %s",
            KdNet.Device.Bus,
            ((PCI_SLOT_NUMBER *)&KdNet.Device.Slot)->u.bits.DeviceNumber,
            ((PCI_SLOT_NUMBER *)&KdNet.Device.Slot)->u.bits.FunctionNumber,
            KdNet.Device.VendorID,
            KdNet.Device.DeviceID,
            KdNet.Device.BaseClass,
            KdNet.Device.SubClass,
            Name[0] != ANSI_NULL ? Name : "(not found)")))
    {
        KdNetTrace(Buffer);
    }

    /* Hand the module its imports, take its exports, and learn how much
     * hardware context it needs for this device. */
    KdNetBuildImportTable();
    Status = KdInitializeLibrary(&KdNet.Imports, LoaderBlock->LoadOptions, &KdNet.Device);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("extensibility module KdInitializeLibrary failed", Status);
        return Status;
    }
    if (KdNet.Exports.KdInitializeController == NULL ||
        KdNet.Exports.KdGetRxPacket == NULL ||
        KdNet.Exports.KdReleaseRxPacket == NULL ||
        KdNet.Exports.KdGetTxPacket == NULL ||
        KdNet.Exports.KdSendTxPacket == NULL ||
        KdNet.Exports.KdGetPacketAddress == NULL ||
        KdNet.Exports.KdGetPacketLength == NULL)
    {
        /* A byte-based (serial) module: not a network device. */
        KdNetTrace("extensibility module has no packet interface");
        return STATUS_NOT_SUPPORTED;
    }

    Length = KdNet.Device.Memory.Length;
    if (Length == 0 && KdNet.Exports.KdGetHardwareContextSize != NULL)
        Length = KdNet.Exports.KdGetHardwareContextSize(&KdNet.Device);
    if (Length == 0 || Length > MAX_HARDWARE_CONTEXT_SIZE)
    {
        KdNetTraceStatus("unusable hardware context size", Length);
        return STATUS_INVALID_PARAMETER;
    }
    KdNet.Device.Memory.Length = Length;
    KdNet.Device.Memory.MaxEnd.QuadPart = MAXULONG;
    KdNet.Device.Memory.Cached = FALSE;
    KdNet.Device.Memory.Aligned = TRUE;
    KdNet.Device.TransportData.HwContextSize = Length;

    /* Map the BARs, enable decoding and bus mastering, and allocate the
     * hardware context from the loader's free memory. */
    Status = KdSetupPciDeviceForDebugging(LoaderBlock, &KdNet.Device);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("PCI setup of the debug device failed", Status);
        return Status;
    }
    KdNetTraceDevice("debug device");
    if (KdNet.Device.Memory.VirtualAddress == NULL)
    {
        KdNetTrace("no hardware context was allocated");
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(KdNet.Device.Memory.VirtualAddress, Length);

    KdNet.Hardware = KdNet.Device.Memory.VirtualAddress;
    KdNet.Shared.Hardware = KdNet.Hardware;
    KdNet.Shared.Device = &KdNet.Device;
    KdNet.Shared.TargetMacAddress = KdNet.TargetMac;
    KdNet.Shared.LinkState = &KdNet.LinkState;

    Status = KdNet.Exports.KdInitializeController(&KdNet.Shared);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("extensibility module KdInitializeController failed", Status);
        if (KdNet.ModuleErrorStatus != STATUS_SUCCESS)
            KdNetTraceStatus("module error status", KdNet.ModuleErrorStatus);
        return Status;
    }
    KdNetTraceMac("target MAC", KdNet.TargetMac);
    if (NT_SUCCESS(RtlStringCbPrintfA(Buffer, sizeof(Buffer),
                                      "link %s, %lu Mbps, %s duplex",
                                      KdNet.LinkState ? "up" : "down",
                                      KdNet.Shared.LinkSpeed,
                                      KdNet.Shared.LinkDuplex ? "full" : "half")))
    {
        KdNetTrace(Buffer);
    }

    KdNet.ModuleReady = TRUE;
    return STATUS_SUCCESS;
}

static BOOLEAN
KdNetSendProtected(_In_ UCHAR Type,
                   _In_reads_bytes_(PayloadLength) const UCHAR *Payload,
                   _In_ ULONG PayloadLength)
{
    KDNET_STATUS Status;
    size_t PacketLength;

    Status = KdNetEncodePacket(&KdNet.Crypto,
                               1,
                               Type,
                               KdNet.SendSequence++,
                               KDNET_DIRECTION_TARGET,
                               Payload,
                               PayloadLength,
                               KdNet.SendPacket,
                               sizeof(KdNet.SendPacket),
                               &PacketLength);
    if (Status != KdNetStatusSuccess)
    {
        CHAR Buffer[128];

        if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                          sizeof(Buffer),
                                          "outer encode failed: type %u status %u",
                                          Type,
                                          (ULONG)Status)))
        {
            KdNetTrace(Buffer);
        }
        return FALSE;
    }
    if (!KdNetSendUdp(KdNet.SendPacket, (ULONG)PacketLength))
    {
        CHAR Buffer[128];

        if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                          sizeof(Buffer),
                                          "UDP transmit failed: outer type %u length %Iu",
                                          Type,
                                          PacketLength)))
        {
            KdNetTrace(Buffer);
        }
        return FALSE;
    }
    return TRUE;
}

/* Diagnostics only, never the screen: safe from the break-in poll, which runs
 * from the clock interrupt long after the boot display has been handed over. */
static VOID
KdNetTraceQuiet(_In_ PCSTR Message)
{
    CHAR Buffer[256];
    PCSTR Next;

    if (!NT_SUCCESS(RtlStringCbPrintfA(Buffer, sizeof(Buffer), "[KDNET] %s\r\n", Message)))
        return;
    for (Next = Buffer;
         *Next != ANSI_NULL && KdNet.TraceLength < sizeof(KdNet.TraceBuffer);
         ++Next)
    {
        KdNet.TraceBuffer[KdNet.TraceLength++] = *Next;
    }
}

/*
 * The debugger's presence, as kd64 sees it.  Like KDCOM, a transport with no
 * debugger on the other end says so through KdDebuggerNotPresent: kd64 then
 * drops DbgPrint and symbol-load notifications instead of handing them to us,
 * and SharedUserData tells user mode the same thing.
 */
static VOID
KdNetSetDebuggerAttached(_In_ BOOLEAN Attached)
{
    KdNet.DebuggerAttached = Attached;
    KD_DEBUGGER_NOT_PRESENT = !Attached;
    if (Attached)
        SharedUserData->KdDebuggerEnabled |= 0x00000002;
    else
        SharedUserData->KdDebuggerEnabled &= ~0x00000002;
}

/*
 * One step towards a debugger, without waiting for anything: resolve the host
 * if that is still outstanding, otherwise Poke it.  The answers are taken by
 * KdNetPollDatagram (ARP) and KdNetReceiveExpected (the Poke response), so
 * whichever path reads the wire next completes the attach.
 */
static BOOLEAN
KdNetSendAttachProbe(VOID)
{
    static const UCHAR Broadcast[IEEE_802_ADDR_LENGTH] =
        { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    static const UCHAR Empty[IEEE_802_ADDR_LENGTH] = { 0 };
    size_t PokeLength;

    if (!KdNet.HostMacValid)
    {
        KdNetSendArp(ARP_OPERATION_REQUEST, Broadcast, Empty);
        return FALSE;
    }
    if (!KdNet.PokeReady)
    {
        KdNetGenerateClientKey();
        if (KdNetBuildPokePayload(KdNet.ClientKey,
                                  KdNet.Poke,
                                  sizeof(KdNet.Poke),
                                  &PokeLength) != KdNetStatusSuccess)
        {
            return FALSE;
        }
        KdNet.PokeLength = (ULONG)PokeLength;
        KdNet.PokeReady = TRUE;
    }
    return KdNetSendProtected(KDNET_PACKET_TYPE_CONTROL,
                              KdNet.Poke,
                              KdNet.PokeLength);
}

/* A debugger answered a Poke.  Called with the wire owned by the debugger side
 * (from KdNetReceiveExpected), so whatever context that is - boot, the
 * break-in poll on a live machine, or a stopped one - the attach is the same. */
static VOID
KdNetHandleControlResponse(_In_ const KDNET_PACKET_INFO *PacketInfo)
{
    UCHAR PreviousKey[KDNET_DATA_KEY_SIZE];
    BOOLEAN HadKey, NewSession;
    KDNET_STATUS Status;
    size_t InnerLength;

    /* Nothing was asked: a stale answer to some other target's Poke. */
    if (!KdNet.PokeReady)
        return;

    HadKey = KdNet.Crypto.DataKeyValid != 0;
    RtlCopyMemory(PreviousKey, KdNet.Crypto.DataKey, sizeof(PreviousKey));
    Status = KdNetProcessResponsePayload(&KdNet.Crypto,
                                         KdNet.ClientKey,
                                         PacketInfo->Payload,
                                         PacketInfo->PayloadLength);
    if (Status != KdNetStatusSuccess)
    {
        KdNetTraceQuiet("debugger handshake authentication failed");
        KdNetFlushDiagnostics();
        return;
    }

    /* The same keys again is the debugger answering a repeated Poke (one sent
     * while it was slow, or after we gave up on it): its KD session is ours
     * already and must not be reset under it.  New keys are a new debugger,
     * which starts from a fresh session and waits for the initial packet. */
    NewSession = !HadKey ||
                 RtlCompareMemory(PreviousKey,
                                  KdNet.Crypto.DataKey,
                                  sizeof(PreviousKey)) != sizeof(PreviousKey);
    if (NewSession)
    {
        KdPacketSessionInitialize(&KdNet.Session, 3);
        KdNet.BreakInPending = FALSE;
        if (KdPacketEncodeUnused(KdNet.InnerPacket,
                                 sizeof(KdNet.InnerPacket),
                                 &InnerLength) != KdPacketStatusSuccess ||
            !KdNetSendProtected(KDNET_PACKET_TYPE_DATA,
                                KdNet.InnerPacket,
                                (ULONG)InnerLength))
        {
            KdNetTraceQuiet("failed to send initial inner KD packet");
        }
    }
    if (!KdNet.DebuggerAttached || NewSession)
    {
        KdNetTraceQuiet(NewSession ? "debugger attached; inner KD session ready" :
                                     "debugger re-attached to the running session");
    }
    KdNetSetDebuggerAttached(TRUE);
    KdNetFlushDiagnostics();
}

static KDSTATUS
KdNetReceiveExpected(_In_ ULONG ExpectedType,
                     _Out_opt_ PSTRING MessageHeader,
                     _Out_opt_ PSTRING MessageData,
                     _Out_opt_ PULONG DataLength,
                     _Inout_opt_ PKD_CONTEXT Context,
                     _In_ ULONG PollCount);

/*
 * Wait - by stalling, so this also works on a frozen machine - for at most
 * Rounds Poke round trips.  Each round sends one probe and then services the
 * wire for as long as a debugger may take to answer it.
 */
static BOOLEAN
KdNetWaitForDebugger(_In_ ULONG Rounds)
{
    ULONG Round;
    BOOLEAN Poked;

    for (Round = 0; Round < Rounds && !KdNet.DebuggerAttached; ++Round)
    {
        Poked = KdNetSendAttachProbe();
        KdNetFlushDiagnostics();
        KdNetReceiveExpected(PACKET_TYPE_KD_POLL_BREAKIN,
                             NULL, NULL, NULL, NULL,
                             Poked ? KDNET_LONG_WAIT_POLLS : KDNET_SHORT_WAIT_POLLS);
    }
    return KdNet.DebuggerAttached;
}

/*
 * The break-in poll with no debugger attached.  This is where a debugger that
 * was started after the target - or restarted - gets picked up, so it runs on
 * every poll, but it costs a poll nothing beyond one transmit per probe
 * interval: the answer is read by the ordinary non-blocking receive that
 * follows.  The adapter's link may come up long after boot; until it does the
 * probes are simply lost, and the first one after that gets through.
 */
static VOID
KdNetProbeForDebugger(VOID)
{
    ULONGLONG Now;

    Now = KeQueryInterruptTime();
    if (KdNet.ProbeSent && Now - KdNet.LastProbeTime < KDNET_ATTACH_PROBE_INTERVAL)
        return;
    if (!KdNet.ProbeSent)
        KdNetTraceQuiet("no debugger attached; announcing the target from the break-in poll");
    KdNet.ProbeSent = TRUE;
    KdNet.LastProbeTime = Now;
    KdNetSendAttachProbe();
    KdNetFlushDiagnostics();
}

/*
 * KDCOM's rule for what may be given up on when no debugger takes it: output,
 * symbol-load notifications and the first file request.  Everything else - an
 * exception or breakpoint, a prompt - stops the machine for a debugger to look
 * at, so it waits for one, as Windows does.
 */
static BOOLEAN
KdNetPacketMayBeDropped(_In_ ULONG PacketType, _In_ PSTRING MessageHeader)
{
    ULONG MessageId;

    if (MessageHeader->Length < sizeof(ULONG))
        return TRUE;
    MessageId = *(ULONG UNALIGNED *)MessageHeader->Buffer;
    switch (PacketType)
    {
        case PACKET_TYPE_KD_DEBUG_IO:
            return MessageId == DbgKdPrintStringApi;
        case PACKET_TYPE_KD_STATE_CHANGE32:
        case PACKET_TYPE_KD_STATE_CHANGE64:
            return MessageId == DbgKdLoadSymbolsStateChange;
        case PACKET_TYPE_KD_FILE_IO:
            return MessageId == DbgKdCreateFileApi;
        default:
            return FALSE;
    }
}

static BOOLEAN
KdNetSendControl(_In_ USHORT Type, _In_ ULONG Id)
{
    KD_PACKET_STATUS Status;
    size_t Length;

    Status = KdPacketEncodeControl(Type, Id,
                                   KdNet.InnerPacket,
                                   sizeof(KdNet.InnerPacket),
                                   &Length);
    return Status == KdPacketStatusSuccess &&
           KdNetSendProtected(KDNET_PACKET_TYPE_DATA,
                              KdNet.InnerPacket,
                              (ULONG)Length);
}

static KDSTATUS
KdNetReceiveExpected(_In_ ULONG ExpectedType,
                     _Out_opt_ PSTRING MessageHeader,
                     _Out_opt_ PSTRING MessageData,
                     _Out_opt_ PULONG DataLength,
                     _Inout_opt_ PKD_CONTEXT Context,
                     _In_ ULONG PollCount)
{
    KDNET_PACKET_INFO PacketInfo;
    KD_PACKET_VIEW View;
    KD_PACKET_SESSION_RESULT Result;
    KDNET_STATUS NetStatus;
    KD_PACKET_STATUS PacketStatus;
    ULONG PacketLength, HeaderLength, Remaining;

    if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN && KdNet.BreakInPending)
    {
        KdNet.BreakInPending = FALSE;
        return KdPacketReceived;
    }

    for (;;)
    {
        if (!KdNetPollDatagram(KdNet.Packet,
                               sizeof(KdNet.Packet),
                               &PacketLength,
                               PollCount))
        {
            return KdPacketTimedOut;
        }
        NetStatus = KdNetDecodePacket(&KdNet.Crypto,
                                      KdNet.Packet,
                                      PacketLength,
                                      &PacketInfo);
        if (NetStatus == KdNetStatusSuccess &&
            PacketInfo.Type == KDNET_PACKET_TYPE_CONTROL &&
            PacketInfo.Direction == KDNET_DIRECTION_DEBUGGER)
        {
            KdNetHandleControlResponse(&PacketInfo);
            if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN)
                return KdPacketTimedOut;
            continue;
        }
        if (NetStatus != KdNetStatusSuccess ||
            PacketInfo.Type != KDNET_PACKET_TYPE_DATA ||
            PacketInfo.Direction != KDNET_DIRECTION_DEBUGGER)
        {
            CHAR Buffer[192];

            if (NT_SUCCESS(RtlStringCbPrintfA(
                    Buffer,
                    sizeof(Buffer),
                    "inner receive outer reject: status %u type %u direction %u",
                    (ULONG)NetStatus,
                    NetStatus == KdNetStatusSuccess ? PacketInfo.Type : 0xff,
                    NetStatus == KdNetStatusSuccess ? PacketInfo.Direction : 0xff)))
            {
                KdNetTrace(Buffer);
            }
            KdNetFlushDiagnostics();
            if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN)
                PollCount = 1;
            continue;
        }

        /* Authenticated with this session's keys: a debugger we gave up on
         * (see KdSendPacket) is back - a restarted host that kept the keys
         * talks to us without a new Poke. */
        if (!KdNet.DebuggerAttached)
        {
            KdNetTraceQuiet("debugger resumed the existing session");
            KdNetSetDebuggerAttached(TRUE);
        }

        if (PacketInfo.PayloadLength == 1 &&
            PacketInfo.Payload[0] == BREAKIN_PACKET_BYTE)
        {
            KdNetTrace("debugger break-in byte received");
            KdNetFlushDiagnostics();
            if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN)
                return KdPacketReceived;
            KdNet.BreakInPending = TRUE;
            if (Context != NULL)
                Context->KdpControlCPending = TRUE;
            continue;
        }

        PacketStatus = KdPacketDecode(PacketInfo.Payload,
                                      PacketInfo.PayloadLength,
                                      &View);
        if (PacketStatus != KdPacketStatusSuccess)
        {
            CHAR Buffer[128];

            if (NT_SUCCESS(RtlStringCbPrintfA(Buffer,
                                              sizeof(Buffer),
                                              "inner KD decode failed: status %u payload %Iu",
                                              (ULONG)PacketStatus,
                                              PacketInfo.PayloadLength)))
            {
                KdNetTrace(Buffer);
            }
            KdPacketSessionRejectMalformed(&Result);
            KdNetSendControl(Result.ControlType, Result.ControlId);
            KdNetFlushDiagnostics();
            if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN)
                return KdPacketTimedOut;
            continue;
        }
        PacketStatus = KdPacketSessionProcess(&KdNet.Session, &View, &Result);
        if (PacketStatus != KdPacketStatusSuccess)
            continue;

        if (Result.Event == KdPacketSessionEventResendLast ||
            Result.Event == KdPacketSessionEventReset)
        {
            if (Result.ControlType != KD_PACKET_SESSION_NO_CONTROL)
                KdNetSendControl(Result.ControlType, Result.ControlId);
            return KdPacketNeedsResend;
        }
        if (Result.Event == KdPacketSessionEventSendAcknowledged)
        {
            if (Result.ControlType != KD_PACKET_SESSION_NO_CONTROL)
                KdNetSendControl(Result.ControlType, Result.ControlId);
            if (ExpectedType == PACKET_TYPE_KD_ACKNOWLEDGE)
                return KdPacketReceived;
            continue;
        }
        if (Result.Event != KdPacketSessionEventDataReceived ||
            View.Type != ExpectedType)
        {
            if (Result.ControlType != KD_PACKET_SESSION_NO_CONTROL)
                KdNetSendControl(Result.ControlType, Result.ControlId);
            if (ExpectedType == PACKET_TYPE_KD_POLL_BREAKIN)
                return KdPacketTimedOut;
            continue;
        }

        if (MessageHeader == NULL)
        {
            if (Result.ControlType != KD_PACKET_SESSION_NO_CONTROL)
                KdNetSendControl(Result.ControlType, Result.ControlId);
            return KdPacketReceived;
        }
        HeaderLength = MessageHeader->MaximumLength;
        if (View.PayloadLength < HeaderLength)
        {
            KdNetSendControl(PACKET_TYPE_KD_RESEND, 0);
            continue;
        }
        Remaining = View.PayloadLength - HeaderLength;
        if (MessageData != NULL && Remaining > MessageData->MaximumLength)
        {
            KdNetSendControl(PACKET_TYPE_KD_RESEND, 0);
            continue;
        }

        RtlCopyMemory(MessageHeader->Buffer, View.Payload, HeaderLength);
        MessageHeader->Length = (USHORT)HeaderLength;
        if (MessageData != NULL)
        {
            RtlCopyMemory(MessageData->Buffer,
                          View.Payload + HeaderLength,
                          Remaining);
            MessageData->Length = (USHORT)Remaining;
        }
        if (DataLength != NULL)
            *DataLength = Remaining;

        /*
         * View.Payload points into KdNet.Packet.  Copy the request before
         * acknowledging it so future transmit-buffer changes cannot invalidate
         * the decoded view before the kernel consumes it.
         */
        if (Result.ControlType != KD_PACKET_SESSION_NO_CONTROL)
            KdNetSendControl(Result.ControlType, Result.ControlId);
        return KdPacketReceived;
    }
}

NTSTATUS
NTAPI
KdDebuggerInitialize0(_In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    NTSTATUS Status;

    RtlZeroMemory(&KdNet, sizeof(KdNet));
    KdNet.LoaderBlock = LoaderBlock;
    InbvEnableDisplayString(TRUE);
    KdNetTrace("transport initialization entered");
    if (LoaderBlock == NULL)
    {
        KdNetTrace("loader block is missing");
        return STATUS_INVALID_PARAMETER;
    }
    Status = KdNetConfigureOptions(LoaderBlock->LoadOptions);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("boot option parsing failed", Status);
        return Status;
    }
    KdNetTraceConfiguration();
    Status = KdNetInitializeHardware(LoaderBlock);
    if (!NT_SUCCESS(Status))
    {
        KdNetTraceStatus("hardware initialization failed", Status);
        return Status;
    }

    /* The transport is up.  Whether a debugger is listening is a separate
     * question, answered now if one already is and later otherwise. */
    KdPacketSessionInitialize(&KdNet.Session, 3);
    KdNet.SendSequence = 1;
    KdNet.Initialized = TRUE;
    KdNetSetDebuggerAttached(FALSE);
    KdNetTrace("transport initialized successfully");
    KdNetTrace("looking for a debugger");
    KdNetFlushDiagnostics();
    if (KdNetWaitForDebugger(KDNET_BOOT_ATTACH_ROUNDS))
        KdNetTrace("debugger attached during boot");
    else
        KdNetTrace("no debugger yet; it can attach at any time");
    KdNetFlushDiagnostics();
    KdNetRunAutomaticHarvest(KDNET_HARVEST_STATUS |
                             KDNET_HARVEST_NIC |
                             KDNET_HARVEST_LOADER,
                             "phase0");
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
KdDebuggerInitialize1(_In_opt_ PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    if (!KdNet.Initialized)
        return STATUS_DEVICE_NOT_READY;
    if (LoaderBlock != NULL)
        KdNet.LoaderBlock = LoaderBlock;
    KdNetRunAutomaticHarvest(KDNET_HARVEST_STATUS |
                             KDNET_HARVEST_NIC |
                             KDNET_HARVEST_PCI,
                             "phase1");
    return STATUS_SUCCESS;
}

VOID
NTAPI
KdSendPacket(_In_ ULONG PacketType,
             _In_ PSTRING MessageHeader,
             _In_opt_ PSTRING MessageData,
             _Inout_ PKD_CONTEXT Context)
{
    KD_PACKET_STATUS Status;
    KD_PACKET_SESSION_RESULT Result;
    KDSTATUS ReceiveStatus;
    uint32_t PacketId;
    ULONG Retry, Retries;
    size_t InnerLength;

    if (!KdNet.Initialized || MessageHeader == NULL)
        return;
    if (!KdNet.DebuggerAttached)
    {
        if (KdNetPacketMayBeDropped(PacketType, MessageHeader))
        {
            KdNetSetDebuggerAttached(FALSE);
            return;
        }

        /* A stop.  As on Windows, it waits for a debugger to attach. */
        KdNetTrace("target stopped; waiting for a debugger to attach");
        KdNetFlushDiagnostics();
        while (!KdNetWaitForDebugger(1))
            NOTHING;
    }
    Status = KdPacketSessionBeginSend(&KdNet.Session, &PacketId);
    if (Status != KdPacketStatusSuccess)
    {
        KdNetTrace("KdSendPacket: session rejected begin-send");
        KdNetFlushDiagnostics();
        return;
    }
    Status = KdPacketEncodeData((USHORT)PacketType,
                                PacketId,
                                (const UCHAR *)MessageHeader->Buffer,
                                MessageHeader->Length,
                                MessageData != NULL ?
                                    (const UCHAR *)MessageData->Buffer : NULL,
                                MessageData != NULL ? MessageData->Length : 0,
                                KdNet.LastInnerPacket,
                                sizeof(KdNet.LastInnerPacket),
                                &InnerLength);
    if (Status != KdPacketStatusSuccess)
    {
        KdNetTrace("KdSendPacket: inner packet encoding failed");
        KdNetFlushDiagnostics();
        KdPacketSessionInitialize(&KdNet.Session, 3);
        return;
    }
    KdNet.LastInnerPacketLength = (ULONG)InnerLength;

    Retries = Context != NULL ? Context->KdpDefaultRetries : 3;
    if (Retries == 0 || Retries > 10)
        Retries = 3;
    for (Retry = 0; Retry < Retries; ++Retry)
    {
        if (!KdNetSendProtected(KDNET_PACKET_TYPE_DATA,
                                KdNet.LastInnerPacket,
                                KdNet.LastInnerPacketLength))
        {
            continue;
        }
        ReceiveStatus = KdNetReceiveExpected(PACKET_TYPE_KD_ACKNOWLEDGE,
                                             NULL, NULL, NULL,
                                             Context,
                                             KDNET_LONG_WAIT_POLLS);
        if (ReceiveStatus == KdPacketReceived)
        {
            return;
        }
        if (ReceiveStatus == KdPacketTimedOut)
        {
            KdNetTrace("KdSendPacket: acknowledgement timed out");
            KdNetFlushDiagnostics();
            KdPacketSessionTimeout(&KdNet.Session, &Result);
            if (Result.Event == KdPacketSessionEventRetryLimit)
            {
                KdNetTrace("KdSendPacket: session retry limit reached");
                break;
            }
        }
    }
    KdNetTrace("KdSendPacket: retries exhausted; resetting inner session");
    KdNetFlushDiagnostics();
    KdPacketSessionInitialize(&KdNet.Session, 3);

    /* Nobody took output that may be dropped: the debugger is gone, as far as
     * KDCOM would be concerned.  Stop paying a timeout for every DbgPrint and
     * go back to announcing the target, so this debugger - or a new one - can
     * pick it up again from the break-in poll. */
    if (KdNetPacketMayBeDropped(PacketType, MessageHeader))
    {
        KdNetTrace("debugger stopped answering; detached");
        KdNetFlushDiagnostics();
        KdNet.ProbeSent = FALSE;
        KdNetSetDebuggerAttached(FALSE);
    }
}

KDSTATUS
NTAPI
KdReceivePacket(_In_ ULONG PacketType,
                _Out_opt_ PSTRING MessageHeader,
                _Out_opt_ PSTRING MessageData,
                _Out_opt_ PULONG DataLength,
                _Inout_opt_ PKD_CONTEXT Context)
{
    ULONG PollCount;

    if (!KdNet.Initialized)
        return KdPacketTimedOut;
    if (!KdNet.DebuggerAttached)
    {
        if (PacketType == PACKET_TYPE_KD_POLL_BREAKIN)
        {
            KdNetProbeForDebugger();
        }
        else
        {
            /* kd64 is waiting for an answer to something nobody received.
             * Once a debugger attaches, have it sent again. */
            return KdNetWaitForDebugger(1) ? KdPacketNeedsResend :
                                             KdPacketTimedOut;
        }
    }
    PollCount = (PacketType == PACKET_TYPE_KD_POLL_BREAKIN) ? 1 :
                                                              KDNET_LONG_WAIT_POLLS;
    return KdNetReceiveExpected(PacketType,
                                MessageHeader,
                                MessageData,
                                DataLength,
                                Context,
                                PollCount);
}

NTSTATUS NTAPI KdD0Transition(VOID)
{
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI KdD3Transition(VOID)
{
    return STATUS_SUCCESS;
}

/*
 * kd64 calls KdSave once every other processor is frozen (KdEnterDebugger, and
 * again from KdReportProcessorChange for a processor switch) and KdRestore just
 * before it thaws them.  That is exactly the window in which a ring-lock holder
 * can never make progress, so it is the window in which the debugger must steal
 * the ring rather than wait for it.  See the ring lock commentary above.
 */
NTSTATUS NTAPI KdSave(_In_ BOOLEAN SleepTransition)
{
    UNREFERENCED_PARAMETER(SleepTransition);
    InterlockedIncrement(&KdNetDebuggerFrozenDepth);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI KdRestore(_In_ BOOLEAN SleepTransition)
{
    UNREFERENCED_PARAMETER(SleepTransition);
    if (KdNetDebuggerFrozenDepth > 0)
        InterlockedDecrement(&KdNetDebuggerFrozenDepth);
    return STATUS_SUCCESS;
}
