/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A second station on the guest's Ethernet segment
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 *   netprobe UDP_QEMU UDP_LOCAL SECONDS [-tcp PORT]...
 *
 * Joins the segment through a QEMU "-netdev dgram" hub port as 10.0.2.99
 * (52:54:00:99:99:99) and, without any help from the guest:
 *   - logs the DHCP exchange it overhears and takes the address QEMU's
 *     DHCP server hands out;
 *   - resolves that address with ARP and answers ARP for 10.0.2.99;
 *   - pings it with payload sizes that put the guest's reply frames on and
 *     around the USB packet boundaries (512 and 1024 bytes, with and without
 *     the AX88179 / RTL8153 8-byte transmit header) and checks every byte
 *     that comes back;
 *   - sends TCP SYNs to the given ports and reports SYN-ACK or RST.
 * Only frames from the guest's MAC count: QEMU's user network shares the
 * hub.  Prints a RESULT line and exits 0 if DHCP, ARP and every ping
 * worked.
 */

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int Fd;
static struct sockaddr_in Peer;
static uint64_t StartUs;

static const uint8_t MyMac[6] = { 0x52, 0x54, 0x00, 0x99, 0x99, 0x99 };
static const uint8_t MyIp[4] = { 10, 0, 2, 99 };
static const uint8_t Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

static uint8_t GuestMac[6], GuestIp[4];
static int HaveLease, HaveArp;
static unsigned long GuestFrames, GuestArps, DhcpSeen;

static uint64_t NowUs(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + tv.tv_usec;
}

static void Log(const char *Fmt, ...)
{
    va_list a;

    printf("[%9.3f] ", (NowUs() - StartUs) / 1e6);
    va_start(a, Fmt);
    vprintf(Fmt, a);
    va_end(a);
    fflush(stdout);
}

static uint16_t Csum(const uint8_t *p, int n, uint32_t Sum)
{
    int i;

    for (i = 0; i + 1 < n; i += 2)
        Sum += (p[i] << 8) | p[i + 1];
    if (n & 1)
        Sum += p[n - 1] << 8;
    while (Sum >> 16)
        Sum = (Sum & 0xffff) + (Sum >> 16);
    return (uint16_t)~Sum;
}

static void Send(const uint8_t *f, int n)
{
    sendto(Fd, f, n, 0, (struct sockaddr *)&Peer, sizeof(Peer));
}

static int EthHeader(uint8_t *f, const uint8_t *Dst, uint16_t Type)
{
    memcpy(f, Dst, 6);
    memcpy(f + 6, MyMac, 6);
    f[12] = Type >> 8;
    f[13] = (uint8_t)Type;
    return 14;
}

static void SendArp(int Op, const uint8_t *Tha, const uint8_t *Tpa, const uint8_t *Dst)
{
    uint8_t f[60] = { 0 };
    uint8_t *a = f + EthHeader(f, Dst, 0x0806);

    a[0] = 0; a[1] = 1; a[2] = 8; a[3] = 0; a[4] = 6; a[5] = 4;
    a[6] = 0; a[7] = (uint8_t)Op;
    memcpy(a + 8, MyMac, 6);
    memcpy(a + 14, MyIp, 4);
    memcpy(a + 18, Tha, 6);
    memcpy(a + 24, Tpa, 4);
    Send(f, 60);
}

static int IpHeader(uint8_t *ip, int Proto, int PayloadLen)
{
    static uint16_t Id = 1;

    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[2] = (uint8_t)((20 + PayloadLen) >> 8);
    ip[3] = (uint8_t)(20 + PayloadLen);
    ip[4] = (uint8_t)(Id >> 8);
    ip[5] = (uint8_t)Id++;
    ip[8] = 64;
    ip[9] = (uint8_t)Proto;
    memcpy(ip + 12, MyIp, 4);
    memcpy(ip + 16, GuestIp, 4);
    {
        uint16_t c = Csum(ip, 20, 0);
        ip[10] = c >> 8;
        ip[11] = (uint8_t)c;
    }
    return 20;
}

static void SendPing(uint16_t Seq, int Size)
{
    uint8_t f[1514];
    int o = EthHeader(f, GuestMac, 0x0800), i;
    uint8_t *icmp;
    uint16_t c;

    o += IpHeader(f + o, 1, 8 + Size);
    icmp = f + o;
    icmp[0] = 8; icmp[1] = 0; icmp[2] = icmp[3] = 0;
    icmp[4] = 0x55; icmp[5] = 0xaa;
    icmp[6] = Seq >> 8; icmp[7] = (uint8_t)Seq;
    for (i = 0; i < Size; i++)
        icmp[8 + i] = (uint8_t)(i * 7 + Seq);
    c = Csum(icmp, 8 + Size, 0);
    icmp[2] = c >> 8;
    icmp[3] = (uint8_t)c;
    Send(f, o + 8 + Size);
}

static void SendTcp(uint16_t Port, uint8_t Flags, uint32_t Seq, uint32_t Ack)
{
    uint8_t f[80], Pseudo[12];
    int o = EthHeader(f, GuestMac, 0x0800);
    uint8_t *t;
    uint32_t s;
    uint16_t c;
    int i;

    o += IpHeader(f + o, 6, 20);
    t = f + o;
    memset(t, 0, 20);
    t[0] = 0xc3; t[1] = 0x50;                   /* source port 50000 */
    t[2] = Port >> 8; t[3] = (uint8_t)Port;
    for (i = 0; i < 4; i++)
    {
        t[4 + i] = (uint8_t)(Seq >> (24 - 8 * i));
        t[8 + i] = (uint8_t)(Ack >> (24 - 8 * i));
    }
    t[12] = 0x50;
    t[13] = Flags;
    t[14] = 0x20; t[15] = 0x00;                 /* window 8192 */
    memcpy(Pseudo, MyIp, 4);
    memcpy(Pseudo + 4, GuestIp, 4);
    Pseudo[8] = 0; Pseudo[9] = 6; Pseudo[10] = 0; Pseudo[11] = 20;
    s = 0;
    for (i = 0; i < 12; i += 2)
        s += (Pseudo[i] << 8) | Pseudo[i + 1];
    c = Csum(t, 20, s);
    t[16] = c >> 8;
    t[17] = (uint8_t)c;
    Send(f, o + 20);
}

/* What the receive loop found for the request in flight. */
static int WantPingSeq = -1, WantPingSize, PingOk, PingBad;
static int WantTcpPort = -1, TcpResult;   /* 1 SYN-ACK, 2 RST */
static uint32_t TcpAck;

static const char *DhcpType(int t)
{
    static const char *n[] = { "?", "DISCOVER", "OFFER", "REQUEST", "DECLINE", "ACK", "NAK",
                               "RELEASE", "INFORM" };
    return t > 0 && t <= 8 ? n[t] : "?";
}

static void OnUdp(const uint8_t *e, const uint8_t *ip, const uint8_t *u, int Len)
{
    int Sport = (u[0] << 8) | u[1], Dport = (u[2] << 8) | u[3];
    const uint8_t *d = u + 8, *opt;
    int Type = 0;

    if (!((Sport == 67 && Dport == 68) || (Sport == 68 && Dport == 67)) || Len < 8 + 240)
        return;
    for (opt = d + 240; opt < u + Len && *opt != 255;)
    {
        if (*opt == 0)
        {
            opt++;
            continue;
        }
        if (opt[0] == 53)
            Type = opt[2];
        opt += 2 + opt[1];
    }
    DhcpSeen++;
    Log("DHCP %-8s from %02x:%02x:%02x:%02x:%02x:%02x client %02x:%02x:%02x:%02x:%02x:%02x "
        "yiaddr %u.%u.%u.%u\n", DhcpType(Type), e[6], e[7], e[8], e[9], e[10], e[11], d[28],
        d[29], d[30], d[31], d[32], d[33], d[16], d[17], d[18], d[19]);
    if (Type == 5 && !HaveLease)
    {
        memcpy(GuestMac, d + 28, 6);
        memcpy(GuestIp, d + 16, 4);
        HaveLease = 1;
        Log("lease: %u.%u.%u.%u for %02x:%02x:%02x:%02x:%02x:%02x\n", GuestIp[0], GuestIp[1],
            GuestIp[2], GuestIp[3], GuestMac[0], GuestMac[1], GuestMac[2], GuestMac[3],
            GuestMac[4], GuestMac[5]);
    }
}

static void OnFrame(const uint8_t *f, int n)
{
    uint16_t Type;
    const uint8_t *ip;
    int Ihl, IpLen;

    if (n < 14 || !memcmp(f + 6, MyMac, 6))
        return;
    Type = (f[12] << 8) | f[13];
    if (HaveLease && !memcmp(f + 6, GuestMac, 6))
        GuestFrames++;

    if (Type == 0x0806 && n >= 42)
    {
        const uint8_t *a = f + 14;
        int Op = a[7];

        if (HaveLease && !memcmp(f + 6, GuestMac, 6))
        {
            GuestArps++;
            if (Op == 2 && !memcmp(a + 14, GuestIp, 4) && !HaveArp)
            {
                HaveArp = 1;
                Log("ARP: %u.%u.%u.%u is at %02x:%02x:%02x:%02x:%02x:%02x\n", a[14], a[15],
                    a[16], a[17], a[8], a[9], a[10], a[11], a[12], a[13]);
            }
        }
        if (Op == 1 && !memcmp(a + 24, MyIp, 4))
        {
            Log("ARP: %u.%u.%u.%u asks for 10.0.2.99, answering\n", a[14], a[15], a[16],
                a[17]);
            SendArp(2, a + 8, a + 14, f + 6);
        }
        return;
    }
    if (Type != 0x0800 || n < 34)
        return;
    ip = f + 14;
    Ihl = (ip[0] & 15) * 4;
    IpLen = (ip[2] << 8) | ip[3];
    if (IpLen + 14 > n)
        return;

    if (ip[9] == 17)
    {
        OnUdp(f, ip, ip + Ihl, IpLen - Ihl);
        return;
    }
    if (!HaveLease || memcmp(f + 6, GuestMac, 6) || memcmp(ip + 16, MyIp, 4))
        return;

    if (ip[9] == 1)
    {
        const uint8_t *icmp = ip + Ihl;
        int Size = IpLen - Ihl - 8, Seq = (icmp[6] << 8) | icmp[7], i, Good = 1;

        if (icmp[0] != 0 || Seq != WantPingSeq)
            return;
        if (Size != WantPingSize || Csum(icmp, IpLen - Ihl, 0) != 0)
            Good = 0;
        for (i = 0; Good && i < Size; i++)
            if (icmp[8 + i] != (uint8_t)(i * 7 + Seq))
                Good = 0;
        if (Good)
            PingOk = 1;
        else
            PingBad = 1;
    }
    else if (ip[9] == 6)
    {
        const uint8_t *t = ip + Ihl;
        int Sport = (t[0] << 8) | t[1];

        if (Sport != WantTcpPort)
            return;
        if ((t[13] & 0x12) == 0x12)
        {
            TcpResult = 1;
            TcpAck = ((uint32_t)t[4] << 24 | t[5] << 16 | t[6] << 8 | t[7]) + 1;
        }
        else if (t[13] & 0x04)
            TcpResult = 2;
    }
}

static void Pump(int Ms)
{
    uint64_t End = NowUs() + (uint64_t)Ms * 1000;
    uint8_t Buf[2048];

    while (NowUs() < End)
    {
        struct pollfd p = { Fd, POLLIN, 0 };
        int n;

        if (poll(&p, 1, 10) > 0)
            while ((n = (int)recv(Fd, Buf, sizeof(Buf), MSG_DONTWAIT)) > 0)
                OnFrame(Buf, n);
        if (PingOk || PingBad || TcpResult)
            return;
    }
}

int main(int argc, char **argv)
{
    static const int Sizes[] =
    {
        8, 32, 56, 100, 256, 400,
        /* reply frames of 498..518 bytes: 504 + 8 = 512 (AX88179/RTL8153
         * header), 512 (CDC-ECM) */
        456, 457, 458, 459, 460, 461, 462, 463, 464, 465, 466, 467, 468, 469, 470, 471, 472,
        473, 474, 475, 476,
        /* and around 1016 + 8 = 1024, 1024 */
        968, 970, 972, 973, 974, 975, 976, 978, 980, 981, 982, 983, 984, 986, 988,
        1200, 1400, 1471, 1472,
    };
    int Ports[16], PortCount = 0, Seconds, i, Ok = 0, Lost = 0, Corrupt = 0;
    struct sockaddr_in a;
    uint64_t Deadline;
    char Tcp[256] = "";

    if (argc < 4)
    {
        fprintf(stderr, "usage: %s UDP_QEMU UDP_LOCAL SECONDS [-tcp PORT]...\n", argv[0]);
        return 2;
    }
    for (i = 4; i + 1 < argc; i++)
        if (!strcmp(argv[i], "-tcp") && PortCount < 16)
            Ports[PortCount++] = atoi(argv[++i]);
    Seconds = atoi(argv[3]);
    StartUs = NowUs();
    Deadline = StartUs + (uint64_t)Seconds * 1000000;

    Fd = socket(AF_INET, SOCK_DGRAM, 0);
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)atoi(argv[2]));
    if (bind(Fd, (struct sockaddr *)&a, sizeof(a)))
    {
        perror("bind");
        return 1;
    }
    Peer = a;
    Peer.sin_port = htons((uint16_t)atoi(argv[1]));
    Log("netprobe: 10.0.2.99 on udp %s <-> %s, waiting %d s for a DHCP lease\n", argv[2],
        argv[1], Seconds);

    while (!HaveLease && NowUs() < Deadline)
        Pump(500);
    if (!HaveLease)
    {
        Log("RESULT: FAIL no DHCP lease seen (%lu DHCP messages)\n", DhcpSeen);
        return 1;
    }

    /* Give the guest's stack a moment to configure the address. */
    Pump(3000);
    while (!HaveArp && NowUs() < Deadline)
    {
        SendArp(1, (const uint8_t[6]){ 0 }, GuestIp, Bcast);
        Pump(1000);
    }
    if (!HaveArp)
    {
        Log("RESULT: FAIL lease %u.%u.%u.%u but no ARP reply (%lu frames from the guest)\n",
            GuestIp[0], GuestIp[1], GuestIp[2], GuestIp[3], GuestFrames);
        return 1;
    }

    for (i = 0; i < (int)(sizeof(Sizes) / sizeof(Sizes[0])); i++)
    {
        int Try;

        WantPingSize = Sizes[i];
        for (Try = 0; Try < 3; Try++)
        {
            WantPingSeq = i * 4 + Try + 1;
            PingOk = PingBad = 0;
            SendPing((uint16_t)WantPingSeq, Sizes[i]);
            Pump(2000);
            if (PingOk || PingBad)
                break;
        }
        if (PingOk)
        {
            Ok++;
            if (Try)
                Log("ping %d bytes: reply after %d retries\n", Sizes[i], Try);
        }
        else if (PingBad)
        {
            Corrupt++;
            Log("ping %d bytes: CORRUPT reply\n", Sizes[i]);
        }
        else
        {
            Lost++;
            Log("ping %d bytes: no reply\n", Sizes[i]);
        }
    }
    Log("ping: %d of %d sizes answered intact (%d lost, %d corrupt), frame sizes %d..%d\n",
        Ok, (int)(sizeof(Sizes) / sizeof(Sizes[0])), Lost, Corrupt, 42 + Sizes[0],
        42 + Sizes[sizeof(Sizes) / sizeof(Sizes[0]) - 1]);

    for (i = 0; i < PortCount; i++)
    {
        int Try;
        char One[48];

        WantTcpPort = Ports[i];
        TcpResult = 0;
        for (Try = 0; Try < 3 && !TcpResult; Try++)
        {
            SendTcp((uint16_t)Ports[i], 0x02, 0x10000000u + i, 0);
            Pump(2000);
        }
        if (TcpResult == 1)
            SendTcp((uint16_t)Ports[i], 0x04, 0x10000001u + i, TcpAck);
        snprintf(One, sizeof(One), " %d:%s", Ports[i],
                 TcpResult == 1 ? "SYN-ACK" : TcpResult == 2 ? "RST" : "none");
        strcat(Tcp, One);
        Log("TCP port %d: %s\n", Ports[i],
            TcpResult == 1 ? "SYN-ACK (listening)" : TcpResult == 2 ? "RST (closed)"
                                                                    : "no answer");
    }

    Log("RESULT: %s dhcp %u.%u.%u.%u mac %02x:%02x:%02x:%02x:%02x:%02x arp ok ping %d/%d "
        "tcp%s | %lu frames from the guest\n",
        (Ok && !Lost && !Corrupt) ? "PASS" : "FAIL", GuestIp[0], GuestIp[1], GuestIp[2],
        GuestIp[3], GuestMac[0], GuestMac[1], GuestMac[2], GuestMac[3], GuestMac[4],
        GuestMac[5], Ok, (int)(sizeof(Sizes) / sizeof(Sizes[0])), Tcp[0] ? Tcp : " -",
        GuestFrames);
    return (Ok && !Lost && !Corrupt) ? 0 : 1;
}
