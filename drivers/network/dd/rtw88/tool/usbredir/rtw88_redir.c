/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     The RTL8821CU / RTL8814AU model as a USB device for QEMU
 *              (usbredir)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Serves tool/host/rtw88_sim.c over the usbredir protocol, so a QEMU
 * guest sees a high-speed Realtek device -- 0BDA:C811 with the RTL8811CU's
 * interface (one vendor interface, a bulk-in and three bulk-out pipes), or
 * with -chip 8814a 0BDA:8813, an RTL8814AU (a bulk-in, three bulk-out and
 * an interrupt-in pipe) -- and ReactOS's real USB stack carries every
 * request of rtw88.sys: descriptors, configuration, the vendor register
 * request, the firmware download over bulk-out, and the bulk-in stream
 * with beacons and management responses from the model's access point.
 *
 *   rtw88_redir PORT FIRMWARE [-chip 8821c|8814a] [-v] [-ssid NAME] [-channel N]
 *
 * then in QEMU:
 *   -device qemu-xhci -chardev socket,id=rtw,host=127.0.0.1,port=PORT \
 *   -device usb-redir,chardev=rtw
 * (or chardev-add / device_add on the monitor, to hot-plug it).
 *
 * Every vendor request, bulk transfer and firmware milestone is counted;
 * SIGUSR1 or exit prints the counters, and -v traces them.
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

#include "rtw88_sim.h"

#define MAX_PENDING_IN  64

static rtw88_sim Sim;
static struct usbredirparser *Parser;
static int Fd = -1;
static int Verbose;
static volatile sig_atomic_t DumpStats;
static int Configured;
static uint64_t StartUs;

/* The device the guest sees: one of the two below. */
typedef struct
{
    unsigned int Chip;
    const char *Name;
    uint16_t ProductId;
    uint16_t Bcd;
    uint8_t BulkIn;
    uint8_t BulkOut[3];
    uint8_t InterruptIn;        /* 0: none */
    const uint8_t *Config;
    int ConfigLength;
} REDIR_DEVICE;

static const REDIR_DEVICE *Dev;
#define EP_BULK_IN      (Dev->BulkIn)

static struct
{
    uint64_t id;
    struct usb_redir_bulk_packet_header hdr;
} PendingIn[MAX_PENDING_IN];
static int PendingCount;

static unsigned long CtrlReads, CtrlWrites, CtrlStd, BulkOuts, BulkIns, BulkInBytes;

/* ------------------------------------------------------------------ */

int RtwDbgPrint(const char *Format, ...)
{
    (void)Format;
    return 0;
}

static uint64_t NowUs(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + tv.tv_usec;
}

static void Log(const char *Fmt, ...)
{
    va_list Args;
    double t = (NowUs() - StartUs) / 1e6;

    printf("[%9.3f] ", t);
    va_start(Args, Fmt);
    vprintf(Fmt, Args);
    va_end(Args);
    fflush(stdout);
}

static void PrintStats(void)
{
    Log("stats: ctrl rd %lu wr %lu std %lu | bulk out %lu (pipes %u/%u/%u) in %lu (%lu bytes) | "
        "fw ddma %u pages %u running %d ok %d | h2c box %u pkt %u | tx frames %u mgmt %u bad %u | "
        "rx pkts %u dropped %u | rf ch %u | iqk %u | ap beacons %u probe %u auth %u assoc %u | "
        "data %u dhcp offer %u ack %u arp %u echo %u | reports %u\n",
        CtrlReads, CtrlWrites, CtrlStd, BulkOuts, Sim.bulk_out[0], Sim.bulk_out[1],
        Sim.bulk_out[2], BulkIns, BulkInBytes, Sim.ddma_ops, Sim.rsvd_pages,
        Sim.fw_running, Sim.fw_ok, Sim.h2c_box_writes, Sim.h2c_pkts, Sim.tx_frames,
        Sim.tx_mgmt, Sim.tx_bad_desc, Sim.rx_packets, Sim.rx_dropped,
        sim_rf_channel(&Sim), Sim.iqk_shots, Sim.ap.beacons_sent, Sim.ap.probe_responses,
        Sim.ap.auth_responses, Sim.ap.assoc_responses, Sim.ap.data_frames,
        Sim.ap.dhcp_offers, Sim.ap.dhcp_acks, Sim.ap.arp_replies, Sim.ap.echo_replies,
        Sim.tx_reports);
}

/* ------------------------------------------------------------------ */
/*  Descriptors                                                        */
/* ------------------------------------------------------------------ */

static uint8_t DeviceDescriptor[18] =
{
    18, 1, 0x00, 0x02, 0x00, 0x00, 0x00, 64,
    0xda, 0x0b, 0x00, 0x00, 0x00, 0x00, 1, 2, 3, 1
};

static const uint8_t QualifierDescriptor[10] =
{
    10, 6, 0x00, 0x02, 0x00, 0x00, 0x00, 64, 1, 0
};

#define CONFIG_8821CU (9 + 9 + 4 * 7)
static const uint8_t Config8821CU[CONFIG_8821CU] =
{
    9, 2, CONFIG_8821CU, 0, 1, 1, 0, 0x80, 250,
    9, 4, 0, 0, 4, 0xff, 0xff, 0xff, 2,
    7, 5, 0x84, 2, 0x00, 0x02, 0,
    7, 5, 0x05, 2, 0x00, 0x02, 0,
    7, 5, 0x06, 2, 0x00, 0x02, 0,
    7, 5, 0x07, 2, 0x00, 0x02, 0,
};

/* The endpoint layout is the model's: rtw88 takes the bulk pipes in
 * descriptor order whatever their numbers, and never reads the interrupt
 * pipe (rtw_usb_parse()). */
#define CONFIG_8814AU (9 + 9 + 5 * 7)
static const uint8_t Config8814AU[CONFIG_8814AU] =
{
    9, 2, CONFIG_8814AU, 0, 1, 1, 0, 0x80, 250,
    9, 4, 0, 0, 5, 0xff, 0xff, 0xff, 2,
    7, 5, 0x81, 2, 0x00, 0x02, 0,
    7, 5, 0x02, 2, 0x00, 0x02, 0,
    7, 5, 0x03, 2, 0x00, 0x02, 0,
    7, 5, 0x04, 2, 0x00, 0x02, 0,
    7, 5, 0x85, 3, 0x40, 0x00, 1,
};

static const REDIR_DEVICE Devices[] =
{
    { RTW88_CHIP_8821C, "RTL8821CU", 0xc811, 0x0200, 0x84, { 0x05, 0x06, 0x07 }, 0,
      Config8821CU, sizeof(Config8821CU) },
    { RTW88_CHIP_8814A, "RTL8814AU", 0x8813, 0x0000, 0x81, { 0x02, 0x03, 0x04 }, 0x85,
      Config8814AU, sizeof(Config8814AU) },
};

static int StringDescriptor(uint8_t Index, uint8_t *Out, int Max)
{
    static const char *Strings[] = { NULL, "Realtek", "802.11ac NIC", "123456" };
    const char *s;
    int n, i;

    if (Index == 0)
    {
        uint8_t d[4] = { 4, 3, 0x09, 0x04 };
        n = Max < 4 ? Max : 4;
        memcpy(Out, d, n);
        return n;
    }
    if (Index >= 4)
        return -1;
    s = Strings[Index];
    n = 2 + 2 * (int)strlen(s);
    if (n > Max)
        n = Max;
    Out[0] = (uint8_t)(2 + 2 * strlen(s));
    Out[1] = 3;
    for (i = 2; i + 1 < n; i += 2)
    {
        Out[i] = (uint8_t)s[(i - 2) / 2];
        Out[i + 1] = 0;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/*  usbredir callbacks                                                 */
/* ------------------------------------------------------------------ */

static void OnLog(void *Priv, int Level, const char *Msg)
{
    if (Level <= usbredirparser_warning || Verbose > 1)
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

static void SendDevice(void)
{
    struct usb_redir_interface_info_header Ii;
    struct usb_redir_ep_info_header Ep;
    struct usb_redir_device_connect_header Dc;
    int i;

    memset(&Ii, 0, sizeof(Ii));
    Ii.interface_count = 1;
    Ii.interface[0] = 0;
    Ii.interface_class[0] = 0xff;
    Ii.interface_subclass[0] = 0xff;
    Ii.interface_protocol[0] = 0xff;
    usbredirparser_send_interface_info(Parser, &Ii);

    memset(&Ep, 0, sizeof(Ep));
    for (i = 0; i < 32; i++)
        Ep.type[i] = usb_redir_type_invalid;
    Ep.type[0] = usb_redir_type_control;
    Ep.max_packet_size[0] = 64;
    Ep.type[16] = usb_redir_type_control;
    Ep.max_packet_size[16] = 64;
    /* index = ((address & 0x80) >> 3) | (address & 0x0f) */
    Ep.type[16 + (EP_BULK_IN & 0x0f)] = usb_redir_type_bulk;
    Ep.max_packet_size[16 + (EP_BULK_IN & 0x0f)] = 512;
    for (i = 0; i < 3; i++)
    {
        Ep.type[Dev->BulkOut[i] & 0x0f] = usb_redir_type_bulk;
        Ep.max_packet_size[Dev->BulkOut[i] & 0x0f] = 512;
    }
    if (Dev->InterruptIn)
    {
        Ep.type[16 + (Dev->InterruptIn & 0x0f)] = usb_redir_type_interrupt;
        Ep.max_packet_size[16 + (Dev->InterruptIn & 0x0f)] = 64;
        Ep.interval[16 + (Dev->InterruptIn & 0x0f)] = 1;
    }
    usbredirparser_send_ep_info(Parser, &Ep);

    memset(&Dc, 0, sizeof(Dc));
    Dc.speed = usb_redir_speed_high;
    Dc.device_class = 0;
    Dc.vendor_id = 0x0bda;
    Dc.product_id = Dev->ProductId;
    Dc.device_version_bcd = Dev->Bcd;
    usbredirparser_send_device_connect(Parser, &Dc);
    Log("device 0bda:%04x (%s) connected (high speed)\n", Dev->ProductId, Dev->Name);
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
}

static void OnSetConfiguration(void *Priv, uint64_t Id,
                               struct usb_redir_set_configuration_header *Hdr)
{
    struct usb_redir_configuration_status_header St;

    Configured = Hdr->configuration;
    Log("set configuration %u\n", Hdr->configuration);
    St.status = usb_redir_success;
    St.configuration = Hdr->configuration;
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

    St.status = Hdr->alt == 0 ? usb_redir_success : usb_redir_inval;
    St.interface = Hdr->interface;
    St.alt = 0;
    usbredirparser_send_alt_setting_status(Parser, Id, &St);
}

static void OnGetAltSetting(void *Priv, uint64_t Id,
                            struct usb_redir_get_alt_setting_header *Hdr)
{
    struct usb_redir_alt_setting_status_header St;

    St.status = usb_redir_success;
    St.interface = Hdr->interface;
    St.alt = 0;
    usbredirparser_send_alt_setting_status(Parser, Id, &St);
}

static void OnCancel(void *Priv, uint64_t Id)
{
    int i;

    for (i = 0; i < PendingCount; i++)
    {
        if (PendingIn[i].id == Id)
        {
            struct usb_redir_bulk_packet_header H = PendingIn[i].hdr;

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

static void OnControl(void *Priv, uint64_t Id,
                      struct usb_redir_control_packet_header *Hdr,
                      uint8_t *Data, int DataLen)
{
    struct usb_redir_control_packet_header R = *Hdr;
    uint8_t Buf[256];
    int In = (Hdr->endpoint & 0x80) != 0;
    int n = 0;

    R.status = usb_redir_success;

    if ((Hdr->requesttype & 0x60) == 0x40)              /* vendor */
    {
        if (Hdr->request != 0x05 || Hdr->length == 0 || Hdr->length > 254)
        {
            R.status = usb_redir_stall;
        }
        else if (In)
        {
            if (sim_reg_read(&Sim, Hdr->value, Buf, Hdr->length))
                R.status = usb_redir_stall;
            else
                n = Hdr->length;
            CtrlReads++;
            if (Verbose > 2)
                Log("rd %04x/%u -> %02x%02x%02x%02x\n", Hdr->value, Hdr->length,
                    Buf[0], Buf[1], Buf[2], Buf[3]);
        }
        else
        {
            if (sim_reg_write(&Sim, Hdr->value, Data, DataLen))
                R.status = usb_redir_stall;
            CtrlWrites++;
            if (Verbose > 2 && DataLen >= 1)
                Log("wr %04x/%d <- %02x\n", Hdr->value, DataLen, Data[0]);
        }
    }
    else if ((Hdr->requesttype & 0x60) == 0x00)         /* standard */
    {
        CtrlStd++;
        switch (Hdr->request)
        {
        case 0x06:                                      /* GET_DESCRIPTOR */
        {
            uint8_t Type = Hdr->value >> 8, Index = Hdr->value & 0xff;
            const uint8_t *Src = NULL;
            int Len = 0;

            if (Type == 1)
            {
                Src = DeviceDescriptor;
                Len = sizeof(DeviceDescriptor);
            }
            else if (Type == 2)
            {
                Src = Dev->Config;
                Len = Dev->ConfigLength;
            }
            else if (Type == 6)
            {
                Src = QualifierDescriptor;
                Len = sizeof(QualifierDescriptor);
            }
            else if (Type == 3)
            {
                Len = StringDescriptor(Index, Buf, sizeof(Buf));
                if (Len < 0)
                    R.status = usb_redir_stall;
                else
                    n = Len < Hdr->length ? Len : Hdr->length;
                break;
            }
            else
            {
                R.status = usb_redir_stall;
                break;
            }
            n = Len < Hdr->length ? Len : Hdr->length;
            memcpy(Buf, Src, n);
            if (Verbose)
                Log("GET_DESCRIPTOR type %u index %u len %u -> %d\n", Type, Index,
                    Hdr->length, n);
            break;
        }
        case 0x00:                                      /* GET_STATUS */
            Buf[0] = 0;
            Buf[1] = 0;
            n = Hdr->length < 2 ? Hdr->length : 2;
            break;
        case 0x08:                                      /* GET_CONFIGURATION */
            Buf[0] = (uint8_t)Configured;
            n = 1;
            break;
        case 0x01:                                      /* CLEAR_FEATURE */
        case 0x03:                                      /* SET_FEATURE */
        case 0x05:                                      /* SET_ADDRESS */
        case 0x0b:                                      /* SET_INTERFACE */
            break;
        case 0x09:                                      /* SET_CONFIGURATION */
            Configured = Hdr->value & 0xff;
            Log("SET_CONFIGURATION %u (control)\n", Configured);
            break;
        default:
            R.status = usb_redir_stall;
            break;
        }
    }
    else
    {
        R.status = usb_redir_stall;
    }

    R.length = In ? (uint16_t)n : (uint16_t)DataLen;
    usbredirparser_send_control_packet(Parser, Id, &R, In ? Buf : NULL, In ? n : 0);
    if (Data)
        usbredirparser_free_packet_data(Parser, Data);
}

static void ServePendingIn(void)
{
    static uint8_t Buf[65536];

    while (PendingCount > 0 && Sim.rxq_len > 0)
    {
        struct usb_redir_bulk_packet_header H = PendingIn[0].hdr;
        unsigned int Want = H.length | ((unsigned int)H.length_high << 16);
        unsigned int n;

        if (Want > sizeof(Buf))
            Want = sizeof(Buf);
        n = sim_bulk_in(&Sim, Buf, Want);
        if (n == 0)
            break;

        H.status = usb_redir_success;
        H.length = (uint16_t)n;
        H.length_high = (uint16_t)(n >> 16);
        usbredirparser_send_bulk_packet(Parser, PendingIn[0].id, &H, Buf, (int)n);
        BulkIns++;
        BulkInBytes += n;
        memmove(&PendingIn[0], &PendingIn[1], (PendingCount - 1) * sizeof(PendingIn[0]));
        PendingCount--;
    }
}

static void OnBulk(void *Priv, uint64_t Id, struct usb_redir_bulk_packet_header *Hdr,
                   uint8_t *Data, int DataLen)
{
    struct usb_redir_bulk_packet_header R = *Hdr;

    if (Hdr->endpoint & 0x80)
    {
        if (Hdr->endpoint != EP_BULK_IN || PendingCount >= MAX_PENDING_IN)
        {
            R.status = usb_redir_stall;
            R.length = 0;
            R.length_high = 0;
            usbredirparser_send_bulk_packet(Parser, Id, &R, NULL, 0);
        }
        else
        {
            PendingIn[PendingCount].id = Id;
            PendingIn[PendingCount].hdr = *Hdr;
            PendingCount++;
            ServePendingIn();
        }
    }
    else
    {
        int Pipe = -1, i;

        for (i = 0; i < 3; i++)
            if (Dev->BulkOut[i] == Hdr->endpoint)
                Pipe = i;
        BulkOuts++;
        R.status = usb_redir_success;
        if (Pipe < 0)
            R.status = usb_redir_stall;
        else if (DataLen > 0 && sim_bulk_out(&Sim, (unsigned int)Pipe, Data, DataLen))
        {
            /* The chip's DMA drops a bad descriptor; the transfer itself
             * still completes on the bus. */
            if (Verbose)
                Log("bulk-out pipe %d: descriptor rejected (len %d)\n", Pipe, DataLen);
        }
        if (Verbose > 1)
            Log("bulk-out ep %02x len %d\n", Hdr->endpoint, DataLen);
        usbredirparser_send_bulk_packet(Parser, Id, &R, NULL, 0);
        ServePendingIn();
    }
    if (Data)
        usbredirparser_free_packet_data(Parser, Data);
}

static void OnSignal(int Sig)
{
    DumpStats = 1;
}

static unsigned char *LoadFile(const char *Path, size_t *Length)
{
    FILE *f = fopen(Path, "rb");
    unsigned char *d;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = malloc(n);
    if (fread(d, 1, n, f) != (size_t)n)
    {
        free(d);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *Length = n;
    return d;
}

int main(int argc, char **argv)
{
    static const uint8_t Mac[6] = { 0x00, 0xe0, 0x4c, 0x88, 0x11, 0xc8 };
    static const uint8_t ApMac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    uint32_t Caps[USB_REDIR_CAPS_SIZE] = { 0 };
    const char *Ssid = "ReactOS-rtw88";
    unsigned int Channel = 6;
    struct sockaddr_in Addr;
    unsigned char *Fw;
    size_t FwLen;
    int Listen, i, One = 1;
    uint64_t Last, LastStats;
    unsigned int LastCh = 0;
    int LastFwRunning = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: %s PORT FIRMWARE [-chip 8821c|8814a] [-v] [-ssid NAME] "
                "[-channel N]\n", argv[0]);
        return 2;
    }
    Dev = &Devices[0];
    for (i = 3; i < argc; i++)
    {
        if (!strcmp(argv[i], "-v"))
            Verbose++;
        else if (!strcmp(argv[i], "-chip") && i + 1 < argc)
        {
            i++;
            if (!strcmp(argv[i], "8814a"))
                Dev = &Devices[1];
            else if (strcmp(argv[i], "8821c"))
            {
                fprintf(stderr, "unknown chip %s\n", argv[i]);
                return 2;
            }
        }
        else if (!strcmp(argv[i], "-ssid") && i + 1 < argc)
            Ssid = argv[++i];
        else if (!strcmp(argv[i], "-channel") && i + 1 < argc)
            Channel = (unsigned int)atoi(argv[++i]);
    }

    Fw = LoadFile(argv[2], &FwLen);
    if (!Fw)
    {
        fprintf(stderr, "cannot read %s\n", argv[2]);
        return 2;
    }

    StartUs = NowUs();
    DeviceDescriptor[10] = (uint8_t)Dev->ProductId;
    DeviceDescriptor[11] = (uint8_t)(Dev->ProductId >> 8);
    DeviceDescriptor[12] = (uint8_t)Dev->Bcd;
    DeviceDescriptor[13] = (uint8_t)(Dev->Bcd >> 8);
    sim_init(&Sim, Dev->Chip, Mac, Dev->Chip == RTW88_CHIP_8814A ? 0x01 : 0x00, 1);
    Sim.expect_fw = Fw;
    Sim.expect_fw_len = FwLen;
    Sim.verbose = Verbose > 1;
    sim_ap_init(&Sim, Channel, ApMac, Ssid);
    signal(SIGUSR1, OnSignal);
    signal(SIGPIPE, SIG_IGN);

    Listen = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(Listen, SOL_SOCKET, SO_REUSEADDR, &One, sizeof(One));
    memset(&Addr, 0, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Addr.sin_port = htons((uint16_t)atoi(argv[1]));
    if (bind(Listen, (struct sockaddr *)&Addr, sizeof(Addr)) || listen(Listen, 1))
    {
        perror("bind/listen");
        return 1;
    }
    Log("%s model listening on 127.0.0.1:%s, AP '%s' on channel %u\n",
        Dev->Name, argv[1], Ssid, Channel);

    Fd = accept(Listen, NULL, NULL);
    if (Fd < 0)
    {
        perror("accept");
        return 1;
    }
    Log("QEMU connected\n");

    Parser = usbredirparser_create();
    Parser->priv = NULL;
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
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_connect_device_version);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_ep_info_max_packet_size);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_64bits_ids);
    usbredirparser_caps_set_cap(Caps, usb_redir_cap_32bits_bulk_length);
    usbredirparser_init(Parser, "rtw88-model 1.1", Caps, USB_REDIR_CAPS_SIZE,
                        usbredirparser_fl_usb_host);

    Last = LastStats = NowUs();
    for (;;)
    {
        struct pollfd P = { Fd, POLLIN, 0 };
        uint64_t Now;

        if (usbredirparser_has_data_to_write(Parser))
            P.events |= POLLOUT;
        if (poll(&P, 1, 1) < 0 && errno != EINTR)
            break;
        if (P.revents & (POLLERR | POLLHUP))
        {
            Log("QEMU went away\n");
            break;
        }
        if ((P.revents & POLLIN) && usbredirparser_do_read(Parser) == usbredirparser_read_io_error)
        {
            Log("read error, peer closed\n");
            break;
        }

        Now = NowUs();
        sim_advance(&Sim, Now - Last);
        Last = Now;
        ServePendingIn();

        while (usbredirparser_has_data_to_write(Parser))
            if (usbredirparser_do_write(Parser))
                break;

        if (Sim.fw_running != LastFwRunning)
        {
            LastFwRunning = Sim.fw_running;
            Log("firmware %s (image %s, %u DDMA copies, %u reserved pages)\n",
                Sim.fw_running ? "STARTED" : "stopped", Sim.fw_ok ? "OK" : "not verified",
                Sim.ddma_ops, Sim.rsvd_pages);
        }
        if (sim_rf_channel(&Sim) != LastCh)
        {
            LastCh = sim_rf_channel(&Sim);
            if (Verbose)
                Log("RF tuned to channel %u\n", LastCh);
        }
        if (DumpStats || Now - LastStats > 10000000ULL)
        {
            DumpStats = 0;
            LastStats = Now;
            PrintStats();
        }
    }

    PrintStats();
    return 0;
}
