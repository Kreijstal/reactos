/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A USB Ethernet adapter model served to QEMU over usbredir
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 *   MODEL PORT UDP_QEMU UDP_LOCAL [-v]... [model options]
 *
 * listens on 127.0.0.1:PORT for QEMU's usb-redir chardev and exchanges
 * Ethernet frames with QEMU's
 *   -netdev dgram,id=X,local.type=inet,local.host=127.0.0.1,local.port=UDP_QEMU,
 *           remote.type=inet,remote.host=127.0.0.1,remote.port=UDP_LOCAL
 * which a hub joins to the user-mode network (DHCP server, gateway).
 */

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <usbredirparser.h>

#include "usbdev.h"

#define MAX_PENDING_IN  64
#define RX_RING         512

int Verbose;

static const MODEL *M;
static struct usbredirparser *Parser;
static int Fd = -1, UdpFd = -1;
static struct sockaddr_in UdpPeer;
static uint64_t StartUs;
static volatile sig_atomic_t DumpStats, Quit;
static int Configured;
static uint8_t CurAlt[32];

static struct
{
    uint64_t Id;
    struct usb_redir_bulk_packet_header Hdr;
} PendingIn[MAX_PENDING_IN];
static int PendingCount;

static struct
{
    uint8_t Data[ETH_FRAME_MAX + 4];
    int Length;
} Ring[RX_RING];
static unsigned RingHead, RingTail;

/* Interrupt-in reports wait here until the host polls the endpoint. */
#define INTR_QUEUE 8
static struct
{
    int Started;
    struct
    {
        uint8_t Data[64];
        int Length;
    } Queue[INTR_QUEUE];
    unsigned Head, Tail;
} Intr[16];

static unsigned long CtrlStd, CtrlOther, CtrlStall, BulkOuts, BulkIns, BulkInBytes,
    WireRx, WireTx, WireRxDropped, IntrSent;

/* ------------------------------------------------------------------ */

uint64_t NowUs(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + tv.tv_usec;
}

void Log(const char *Fmt, ...)
{
    va_list Args;

    printf("[%9.3f] ", (NowUs() - StartUs) / 1e6);
    va_start(Args, Fmt);
    vprintf(Fmt, Args);
    va_end(Args);
    fflush(stdout);
}

uint32_t EtherCrcLe(const uint8_t *Data, int Length)
{
    uint32_t Crc = 0xffffffff;
    int i, b;

    for (i = 0; i < Length; i++)
    {
        Crc ^= Data[i];
        for (b = 0; b < 8; b++)
            Crc = (Crc >> 1) ^ (0xedb88320 & -(Crc & 1));
    }
    return ~Crc;
}

/* Linux ether_crc(): the big-endian CRC the multicast hashes use. */
uint32_t EtherCrcBe(const uint8_t *Data, int Length)
{
    uint32_t Crc = 0xffffffff;
    int i, b;

    for (i = 0; i < Length; i++)
    {
        uint8_t Octet = Data[i];
        for (b = 0; b < 8; b++, Octet >>= 1)
            Crc = (Crc << 1) ^ ((((Crc >> 31) ^ Octet) & 1) ? 0x04c11db7 : 0);
    }
    return Crc;
}

static void PrintStats(void)
{
    Log("stats: ctrl std %lu other %lu stalled %lu | bulk out %lu in %lu (%lu bytes) | "
        "intr %lu | wire rx %lu (dropped %lu) tx %lu\n",
        CtrlStd, CtrlOther, CtrlStall, BulkOuts, BulkIns, BulkInBytes, IntrSent, WireRx,
        WireRxDropped, WireTx);
    if (M->Stats)
        M->Stats();
}

/* ------------------------------------------------------------------ */
/*  The wire                                                           */
/* ------------------------------------------------------------------ */

int RxPending(void)
{
    return RingHead != RingTail;
}

int RxPeek(const uint8_t **Frame)
{
    if (RingHead == RingTail)
        return 0;
    *Frame = Ring[RingTail % RX_RING].Data;
    return Ring[RingTail % RX_RING].Length;
}

void RxPop(void)
{
    if (RingHead != RingTail)
        RingTail++;
}

void RxDrop(const char *Why)
{
    if (RingHead == RingTail)
        return;
    WireRxDropped++;
    if (Verbose)
        Log("rx frame dropped: %s\n", Why);
    RingTail++;
}

void WireTransmit(const uint8_t *Frame, int Length)
{
    WireTx++;
    if (Verbose > 1)
        Log("wire tx %d bytes, type %02x%02x\n", Length, Frame[12], Frame[13]);
    sendto(UdpFd, Frame, Length, 0, (struct sockaddr *)&UdpPeer, sizeof(UdpPeer));
}

static void WireReceive(void)
{
    uint8_t Buf[2048];
    int n;

    while ((n = (int)recv(UdpFd, Buf, sizeof(Buf), MSG_DONTWAIT)) > 0)
    {
        if (n < ETH_HLEN || n > ETH_FRAME_MAX)
            continue;
        WireRx++;
        if (RingHead - RingTail >= RX_RING)
        {
            WireRxDropped++;
            continue;
        }
        /* A frame on a real wire is at least 60 bytes before the FCS. */
        memcpy(Ring[RingHead % RX_RING].Data, Buf, n);
        if (n < ETH_ZLEN)
        {
            memset(Ring[RingHead % RX_RING].Data + n, 0, ETH_ZLEN - n);
            n = ETH_ZLEN;
        }
        Ring[RingHead % RX_RING].Length = n;
        RingHead++;
        if (Verbose > 1)
            Log("wire rx %d bytes, type %02x%02x\n", n, Buf[12], Buf[13]);
    }
}

/* ------------------------------------------------------------------ */
/*  usbredir                                                           */
/* ------------------------------------------------------------------ */

static void OnLog(void *Priv, int Level, const char *Msg)
{
    if (Level <= usbredirparser_warning || Verbose > 2)
        Log("usbredir: %s\n", Msg);
}

static int OnRead(void *Priv, uint8_t *Data, int Count)
{
    int r = (int)recv(Fd, Data, Count, MSG_DONTWAIT);

    if (r == 0)
        return -1;
    if (r < 0)
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    return r;
}

static int OnWrite(void *Priv, uint8_t *Data, int Count)
{
    int r = (int)send(Fd, Data, Count, MSG_NOSIGNAL);

    if (r < 0)
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    return r;
}

static const uint8_t *FindConfig(int Value, int *Length)
{
    const uint8_t *c;
    int i, n;

    for (i = 0; (n = M->ConfigDescriptor(i, &c)) > 0; i++)
    {
        if (c[5] == Value)
        {
            *Length = n;
            return c;
        }
    }
    return NULL;
}

/* interface_info and ep_info for the active configuration and alternates,
 * as usbredirhost sends them after every configuration change. */
static void SendInterfaces(void)
{
    struct usb_redir_interface_info_header Ii;
    struct usb_redir_ep_info_header Ep;
    const uint8_t *c;
    int Length, Off, Iface = -1, Alt = 0, i;

    memset(&Ii, 0, sizeof(Ii));
    memset(&Ep, 0, sizeof(Ep));
    for (i = 0; i < 32; i++)
        Ep.type[i] = usb_redir_type_invalid;
    Ep.type[0] = Ep.type[16] = usb_redir_type_control;
    Ep.max_packet_size[0] = Ep.max_packet_size[16] = M->DeviceDescriptor[7];

    /* Before SET_CONFIGURATION, describe the first configuration. */
    Length = M->ConfigDescriptor(0, &c);
    if (Configured)
        c = FindConfig(Configured, &Length);

    for (Off = 0; Off + 2 <= Length && c[Off] >= 2; Off += c[Off])
    {
        const uint8_t *d = c + Off;

        if (d[1] == 4)
        {
            Iface = d[2];
            Alt = d[3];
            if (Alt == 0)
            {
                Ii.interface[Ii.interface_count] = d[2];
                Ii.interface_class[Ii.interface_count] = d[5];
                Ii.interface_subclass[Ii.interface_count] = d[6];
                Ii.interface_protocol[Ii.interface_count] = d[7];
                Ii.interface_count++;
            }
        }
        else if (d[1] == 5 && Iface >= 0 && Alt == CurAlt[Iface & 31])
        {
            int Idx = ((d[2] & 0x80) >> 3) | (d[2] & 0x0f);
            static const uint8_t Types[4] = { usb_redir_type_control, usb_redir_type_iso,
                                              usb_redir_type_bulk, usb_redir_type_interrupt };

            Ep.type[Idx] = Types[d[3] & 3];
            Ep.interval[Idx] = d[6];
            Ep.interface[Idx] = (uint8_t)Iface;
            Ep.max_packet_size[Idx] = Get16(d + 4);
        }
    }
    usbredirparser_send_interface_info(Parser, &Ii);
    usbredirparser_send_ep_info(Parser, &Ep);
}

static void SendDevice(void)
{
    struct usb_redir_device_connect_header Dc;
    const uint8_t *d = M->DeviceDescriptor;

    SendInterfaces();
    memset(&Dc, 0, sizeof(Dc));
    Dc.speed = usb_redir_speed_high;
    Dc.device_class = d[4];
    Dc.device_subclass = d[5];
    Dc.device_protocol = d[6];
    Dc.vendor_id = Get16(d + 8);
    Dc.product_id = Get16(d + 10);
    Dc.device_version_bcd = Get16(d + 12);
    usbredirparser_send_device_connect(Parser, &Dc);
    Log("%s: device %04x:%04x connected (high speed)\n", M->Name, Dc.vendor_id,
        Dc.product_id);
}

static void OnHello(void *Priv, struct usb_redir_hello_header *Hello)
{
    Log("peer hello: %s\n", Hello->version);
    SendDevice();
}

static void OnReset(void *Priv)
{
    Log("bus reset\n");
    Configured = 0;
    memset(CurAlt, 0, sizeof(CurAlt));
    if (M->SetConfiguration)
        M->SetConfiguration(0);
}

static void DoSetConfiguration(int Value)
{
    int Length;

    if (Value && !FindConfig(Value, &Length))
    {
        Log("SET_CONFIGURATION %d: no such configuration\n", Value);
        return;
    }
    Configured = Value;
    memset(CurAlt, 0, sizeof(CurAlt));
    Log("set configuration %d\n", Value);
    if (M->SetConfiguration)
        M->SetConfiguration(Value);
    SendInterfaces();
}

static void OnSetConfiguration(void *Priv, uint64_t Id,
                               struct usb_redir_set_configuration_header *Hdr)
{
    struct usb_redir_configuration_status_header St;
    int Length;

    St.status = (Hdr->configuration == 0 || FindConfig(Hdr->configuration, &Length))
                    ? usb_redir_success : usb_redir_stall;
    if (St.status == usb_redir_success)
        DoSetConfiguration(Hdr->configuration);
    St.configuration = (uint8_t)Configured;
    usbredirparser_send_configuration_status(Parser, Id, &St);
}

static void OnGetConfiguration(void *Priv, uint64_t Id)
{
    struct usb_redir_configuration_status_header St;

    St.status = usb_redir_success;
    St.configuration = (uint8_t)Configured;
    usbredirparser_send_configuration_status(Parser, Id, &St);
}

static void OnSetAltSetting(void *Priv, uint64_t Id,
                            struct usb_redir_set_alt_setting_header *Hdr)
{
    struct usb_redir_alt_setting_status_header St;

    CurAlt[Hdr->interface & 31] = Hdr->alt;
    Log("interface %u: alternate setting %u\n", Hdr->interface, Hdr->alt);
    SendInterfaces();
    if (M->SetInterface)
        M->SetInterface(Hdr->interface, Hdr->alt);
    St.status = usb_redir_success;
    St.interface = Hdr->interface;
    St.alt = Hdr->alt;
    usbredirparser_send_alt_setting_status(Parser, Id, &St);
}

static void OnGetAltSetting(void *Priv, uint64_t Id,
                            struct usb_redir_get_alt_setting_header *Hdr)
{
    struct usb_redir_alt_setting_status_header St;

    St.status = usb_redir_success;
    St.interface = Hdr->interface;
    St.alt = CurAlt[Hdr->interface & 31];
    usbredirparser_send_alt_setting_status(Parser, Id, &St);
}

static void OnCancel(void *Priv, uint64_t Id)
{
    int i;

    for (i = 0; i < PendingCount; i++)
    {
        if (PendingIn[i].Id == Id)
        {
            struct usb_redir_bulk_packet_header H = PendingIn[i].Hdr;

            H.status = usb_redir_cancelled;
            H.length = 0;
            H.length_high = 0;
            usbredirparser_send_bulk_packet(Parser, Id, &H, NULL, 0);
            memmove(&PendingIn[i], &PendingIn[i + 1],
                    (PendingCount - i - 1) * sizeof(PendingIn[0]));
            PendingCount--;
            return;
        }
    }
}

static int StringDescriptor(uint8_t Index, uint8_t *Out, int Max)
{
    const char *s;
    int n, i;

    if (Index == 0)
    {
        uint8_t d[4] = { 4, 3, 0x09, 0x04 };
        n = Max < 4 ? Max : 4;
        memcpy(Out, d, n);
        return n;
    }
    s = M->String(Index);
    if (!s)
        return -1;
    n = 2 + 2 * (int)strlen(s);
    Out[0] = (uint8_t)n;
    Out[1] = 3;
    for (i = 0; s[i]; i++)
    {
        Out[2 + 2 * i] = (uint8_t)s[i];
        Out[3 + 2 * i] = 0;
    }
    return n < Max ? n : Max;
}

static void OnControl(void *Priv, uint64_t Id, struct usb_redir_control_packet_header *Hdr,
                      uint8_t *Data, int DataLen)
{
    struct usb_redir_control_packet_header R = *Hdr;
    static uint8_t Buf[4096];
    int In = (Hdr->endpoint & 0x80) != 0;
    int n = 0;

    R.status = usb_redir_success;

    if ((Hdr->requesttype & 0x60) == 0x00)
    {
        CtrlStd++;
        switch (Hdr->request)
        {
        case 0x06:                                      /* GET_DESCRIPTOR */
        {
            uint8_t Type = Hdr->value >> 8, Index = Hdr->value & 0xff;
            const uint8_t *Src = NULL;
            int Len = -1;

            if (Type == 1)
                Src = M->DeviceDescriptor, Len = 18;
            else if (Type == 2)
                Len = M->ConfigDescriptor(Index, &Src);
            else if (Type == 15 && Get16(M->DeviceDescriptor + 2) >= 0x0201)
            {
                /* BOS: a USB 2.0 device with bcdUSB 2.01 or later has one;
                 * the USB 2.0 Extension says no LPM. */
                static const uint8_t Bos[12] = { 5, 15, 12, 0, 1, 7, 16, 2, 0, 0, 0, 0 };
                Src = Bos;
                Len = sizeof(Bos);
            }
            else if (Type == 3)
            {
                Len = StringDescriptor(Index, Buf, sizeof(Buf));
                Src = Buf;
            }
            if (Len < 0)
            {
                R.status = usb_redir_stall;
                break;
            }
            n = Len < Hdr->length ? Len : Hdr->length;
            if (Src != Buf)
                memcpy(Buf, Src, n);
            if (Verbose)
                Log("GET_DESCRIPTOR type %u index %u len %u -> %d\n", Type, Index,
                    Hdr->length, n);
            break;
        }
        case 0x00:                                      /* GET_STATUS */
            Buf[0] = Buf[1] = 0;
            n = Hdr->length < 2 ? Hdr->length : 2;
            break;
        case 0x08:                                      /* GET_CONFIGURATION */
            Buf[0] = (uint8_t)Configured;
            n = 1;
            break;
        case 0x0a:                                      /* GET_INTERFACE */
            Buf[0] = CurAlt[Hdr->index & 31];
            n = 1;
            break;
        case 0x09:                                      /* SET_CONFIGURATION */
            DoSetConfiguration(Hdr->value & 0xff);
            break;
        case 0x0b:                                      /* SET_INTERFACE */
            CurAlt[Hdr->index & 31] = (uint8_t)Hdr->value;
            SendInterfaces();
            if (M->SetInterface)
                M->SetInterface(Hdr->index, Hdr->value);
            break;
        case 0x01:                                      /* CLEAR_FEATURE */
        case 0x03:                                      /* SET_FEATURE */
        case 0x05:                                      /* SET_ADDRESS */
            break;
        default:
            R.status = usb_redir_stall;
            break;
        }
    }
    else
    {
        CtrlOther++;
        n = M->Control(Hdr->requesttype, Hdr->request, Hdr->value, Hdr->index, Hdr->length,
                       Data, DataLen, Buf);
        if (n < 0)
        {
            R.status = usb_redir_stall;
            n = 0;
        }
        if (n > Hdr->length)
            n = Hdr->length;
    }

    if (R.status != usb_redir_success)
    {
        CtrlStall++;
        if (Verbose)
            Log("control %02x/%02x value %04x index %04x len %u: STALL\n", Hdr->requesttype,
                Hdr->request, Hdr->value, Hdr->index, Hdr->length);
    }
    R.length = In ? (uint16_t)n : (uint16_t)DataLen;
    usbredirparser_send_control_packet(Parser, Id, &R, In ? Buf : NULL, In ? n : 0);
    if (Data)
        usbredirparser_free_packet_data(Parser, Data);
}

static void ServePendingIn(void)
{
    static uint8_t Buf[65536];
    int i = 0;

    while (i < PendingCount)
    {
        struct usb_redir_bulk_packet_header H = PendingIn[i].Hdr;
        unsigned Want = H.length | ((unsigned)H.length_high << 16);
        int n;

        if (Want > sizeof(Buf))
            Want = sizeof(Buf);
        n = M->BulkIn(H.endpoint, Buf, (int)Want);
        if (n <= 0)
        {
            i++;
            continue;
        }
        H.status = usb_redir_success;
        H.length = (uint16_t)n;
        H.length_high = (uint16_t)(n >> 16);
        usbredirparser_send_bulk_packet(Parser, PendingIn[i].Id, &H, Buf, n);
        BulkIns++;
        BulkInBytes += n;
        memmove(&PendingIn[i], &PendingIn[i + 1], (PendingCount - i - 1) * sizeof(PendingIn[0]));
        PendingCount--;
    }
}

static void OnBulk(void *Priv, uint64_t Id, struct usb_redir_bulk_packet_header *Hdr,
                   uint8_t *Data, int DataLen)
{
    struct usb_redir_bulk_packet_header R = *Hdr;

    if (Hdr->endpoint & 0x80)
    {
        if (PendingCount >= MAX_PENDING_IN)
        {
            R.status = usb_redir_stall;
            R.length = R.length_high = 0;
            usbredirparser_send_bulk_packet(Parser, Id, &R, NULL, 0);
        }
        else
        {
            PendingIn[PendingCount].Id = Id;
            PendingIn[PendingCount].Hdr = *Hdr;
            PendingCount++;
            ServePendingIn();
        }
    }
    else
    {
        BulkOuts++;
        if (Verbose > 1)
            Log("bulk-out ep %02x len %d\n", Hdr->endpoint, DataLen);
        M->BulkOut(Hdr->endpoint, Data, DataLen);
        R.status = usb_redir_success;
        usbredirparser_send_bulk_packet(Parser, Id, &R, NULL, 0);
    }
    if (Data)
        usbredirparser_free_packet_data(Parser, Data);
}

static void FlushIntr(int Idx)
{
    struct usb_redir_interrupt_packet_header H;

    while (Intr[Idx].Started && Intr[Idx].Tail != Intr[Idx].Head)
    {
        uint8_t *Data = Intr[Idx].Queue[Intr[Idx].Tail % INTR_QUEUE].Data;
        int Length = Intr[Idx].Queue[Intr[Idx].Tail % INTR_QUEUE].Length;

        H.endpoint = (uint8_t)(0x80 | Idx);
        H.status = usb_redir_success;
        H.length = (uint16_t)Length;
        usbredirparser_send_interrupt_packet(Parser, 0, &H, Data, Length);
        Intr[Idx].Tail++;
        IntrSent++;
        if (Verbose)
            Log("interrupt ep %02x: %d bytes, first %02x %02x\n", H.endpoint, Length, Data[0],
                Data[1]);
    }
}

void IntrReport(uint8_t Endpoint, const uint8_t *Data, int Length)
{
    int Idx = Endpoint & 0x0f;

    if (Intr[Idx].Head - Intr[Idx].Tail >= INTR_QUEUE)
        Intr[Idx].Tail++;       /* the oldest report is lost */
    memcpy(Intr[Idx].Queue[Intr[Idx].Head % INTR_QUEUE].Data, Data, Length);
    Intr[Idx].Queue[Intr[Idx].Head % INTR_QUEUE].Length = Length;
    Intr[Idx].Head++;
    FlushIntr(Idx);
}

static void OnStartInterrupt(void *Priv, uint64_t Id,
                             struct usb_redir_start_interrupt_receiving_header *Hdr)
{
    struct usb_redir_interrupt_receiving_status_header St;
    int Idx = Hdr->endpoint & 0x0f;

    Log("interrupt ep %02x: host started polling\n", Hdr->endpoint);
    Intr[Idx].Started = 1;
    St.status = usb_redir_success;
    St.endpoint = Hdr->endpoint;
    usbredirparser_send_interrupt_receiving_status(Parser, Id, &St);
    FlushIntr(Idx);
}

static void OnStopInterrupt(void *Priv, uint64_t Id,
                            struct usb_redir_stop_interrupt_receiving_header *Hdr)
{
    struct usb_redir_interrupt_receiving_status_header St;

    Log("interrupt ep %02x: host stopped polling\n", Hdr->endpoint);
    Intr[Hdr->endpoint & 0x0f].Started = 0;
    St.status = usb_redir_success;
    St.endpoint = Hdr->endpoint;
    usbredirparser_send_interrupt_receiving_status(Parser, Id, &St);
}

static void OnSignal(int Sig)
{
    if (Sig == SIGUSR1)
        DumpStats = 1;
    else
        Quit = 1;
}

int UsbDevMain(const MODEL *Model, int argc, char **argv)
{
    uint32_t Caps[USB_REDIR_CAPS_SIZE] = { 0 };
    struct sockaddr_in Addr;
    int Listen, i, One = 1;
    uint64_t LastStats;

    M = Model;
    if (argc < 4)
    {
        fprintf(stderr, "usage: %s PORT UDP_QEMU UDP_LOCAL [-v]... [model options]\n",
                argv[0]);
        return 2;
    }
    for (i = 4; i < argc; i++)
    {
        if (!strcmp(argv[i], "-v"))
            Verbose++;
        else if (M->Option)
            i += M->Option(argc, argv, i);
    }

    StartUs = NowUs();
    signal(SIGUSR1, OnSignal);
    signal(SIGTERM, OnSignal);
    signal(SIGINT, OnSignal);
    signal(SIGPIPE, SIG_IGN);
    if (M->Init)
        M->Init();

    UdpFd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&Addr, 0, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Addr.sin_port = htons((uint16_t)atoi(argv[3]));
    if (bind(UdpFd, (struct sockaddr *)&Addr, sizeof(Addr)))
    {
        perror("bind udp");
        return 1;
    }
    UdpPeer = Addr;
    UdpPeer.sin_port = htons((uint16_t)atoi(argv[2]));

    Listen = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(Listen, SOL_SOCKET, SO_REUSEADDR, &One, sizeof(One));
    Addr.sin_port = htons((uint16_t)atoi(argv[1]));
    if (bind(Listen, (struct sockaddr *)&Addr, sizeof(Addr)) || listen(Listen, 1))
    {
        perror("bind/listen");
        return 1;
    }
    Log("%s model listening on 127.0.0.1:%s, wire on udp %s <-> %s\n", M->Name, argv[1],
        argv[3], argv[2]);

    Fd = accept(Listen, NULL, NULL);
    if (Fd < 0)
    {
        perror("accept");
        return 1;
    }
    Log("QEMU connected\n");

    Parser = usbredirparser_create();
    Parser->log_func = OnLog;
    Parser->read_func = OnRead;
    Parser->write_func = OnWrite;
    Parser->hello_func = OnHello;
    Parser->reset_func = OnReset;
    Parser->set_configuration_func = OnSetConfiguration;
    Parser->get_configuration_func = OnGetConfiguration;
    Parser->set_alt_setting_func = OnSetAltSetting;
    Parser->get_alt_setting_func = OnGetAltSetting;
    Parser->cancel_data_packet_func = OnCancel;
    Parser->control_packet_func = OnControl;
    Parser->bulk_packet_func = OnBulk;
    Parser->start_interrupt_receiving_func = OnStartInterrupt;
    Parser->stop_interrupt_receiving_func = OnStopInterrupt;
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_connect_device_version);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_ep_info_max_packet_size);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_64bits_ids);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_32bits_bulk_length);
    usbredirparser_init(Parser, "usbnet-model 1.0", Caps, USB_REDIR_CAPS_SIZE,
                        usbredirparser_fl_usb_host);

    LastStats = NowUs();
    while (!Quit)
    {
        struct pollfd P[2] = { { Fd, POLLIN, 0 }, { UdpFd, POLLIN, 0 } };
        uint64_t Now;

        if (usbredirparser_has_data_to_write(Parser))
            P[0].events |= POLLOUT;
        if (poll(P, 2, 2) < 0 && errno != EINTR)
            break;
        if (P[0].revents & (POLLERR | POLLHUP))
        {
            Log("QEMU went away\n");
            break;
        }
        if ((P[0].revents & POLLIN) &&
            usbredirparser_do_read(Parser) == usbredirparser_read_io_error)
        {
            Log("read error, peer closed\n");
            break;
        }
        if (P[1].revents & POLLIN)
            WireReceive();

        Now = NowUs();
        if (M->Tick)
            M->Tick(Now);
        ServePendingIn();

        while (usbredirparser_has_data_to_write(Parser))
            if (usbredirparser_do_write(Parser))
                break;

        if (DumpStats || Now - LastStats > 30000000ULL)
        {
            DumpStats = 0;
            LastStats = Now;
            PrintStats();
        }
    }

    PrintStats();
    return 0;
}
