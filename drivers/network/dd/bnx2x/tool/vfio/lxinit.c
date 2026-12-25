/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     /init of a Linux test guest: loads Linux bnx2x against the
 *              bnx2xemu model, pings through it, sends TCP streams with and
 *              without TSO and checksum offload, at MTU 1500 and 9000, on a
 *              VLAN and over IPv6, takes the link down again
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The initramfs holds the modules (/lib/modules/*.ko, loaded in the order of
 * /lib/modules/order), the firmware (/lib/firmware/bnx2x/) and this program,
 * linked statically. Module options of bnx2x come from the file
 * /lib/modules/bnx2x.opts. Everything is reported on the console as
 * "LXINIT: ..." lines.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <linux/ethtool.h>
#include <linux/if_vlan.h>
#include <linux/sockios.h>

/* The model's TCP sink checks the stream against this */
#define PATTERN(k)  ((unsigned char)((k) * 7 + ((k) >> 8) + 0x41))

static void
say(const char *fmt, ...)
{
    va_list ap;
    printf("LXINIT: ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static void
done(void)
{
    say("done");
    sync();
    reboot(RB_POWER_OFF);
    for (;;)
        pause();
}

static int
rdfile(const char *p, char *b, int n)
{
    int fd = open(p, O_RDONLY), r;
    if (fd < 0)
        return -1;
    r = read(fd, b, n - 1);
    close(fd);
    if (r < 0)
        r = 0;
    b[r] = 0;
    while (r && (b[r - 1] == '\n'))
        b[--r] = 0;
    return r;
}

static void
load(const char *name, const char *opts)
{
    char p[256];
    int fd;

    snprintf(p, sizeof(p), "/lib/modules/%s", name);
    fd = open(p, O_RDONLY);
    if (fd < 0 || syscall(SYS_finit_module, fd, opts, 0) != 0)
        say("module %s: %s", name, strerror(errno));
    else
        say("module %s loaded%s%s", name, *opts ? ", " : "", opts);
    if (fd >= 0)
        close(fd);
}

static int
ifreq_op(int s, unsigned long op, const char *ifn, struct ifreq *r)
{
    memset(r->ifr_name, 0, sizeof(r->ifr_name));
    strncpy(r->ifr_name, ifn, IFNAMSIZ - 1);
    return ioctl(s, op, r);
}

static void
set_flags(int s, const char *ifn, int up)
{
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    ifreq_op(s, SIOCGIFFLAGS, ifn, &r);
    if (up)
        r.ifr_flags |= IFF_UP;
    else
        r.ifr_flags &= ~IFF_UP;
    if (ifreq_op(s, SIOCSIFFLAGS, ifn, &r))
        say("%s %s: %s", ifn, up ? "up" : "down", strerror(errno));
}

static unsigned short
cksum(const void *d, int n)
{
    const unsigned short *w = d;
    unsigned s = 0;
    for (; n > 1; n -= 2)
        s += *w++;
    if (n)
        s += *(const unsigned char *)w;
    s = (s >> 16) + (s & 0xffff);
    s += s >> 16;
    return (unsigned short)~s;
}

static int
ping_size(const char *ip, int count, int size)
{
    struct sockaddr_in to = { .sin_family = AF_INET };
    int s = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP), got = 0;
    int pmtu = IP_PMTUDISC_DO;

    setsockopt(s, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, sizeof(pmtu));
    inet_pton(AF_INET, ip, &to.sin_addr);
    for (int i = 0; i < count; i++) {
        static unsigned char pkt[9100], in[9200];
        struct icmphdr *h = (struct icmphdr *)pkt;
        struct timespec t0, t1;
        struct pollfd pf = { s, POLLIN, 0 };

        memset(pkt, 0, sizeof(pkt));
        h->type = ICMP_ECHO;
        h->un.echo.id = htons(0x2b2);
        h->un.echo.sequence = htons((unsigned short)i);
        for (int k = 8; k < size; k++)
            pkt[k] = PATTERN(k);
        memcpy(pkt + 8, "linux bnx2x through bnx2xemu", 28);
        h->checksum = cksum(pkt, size);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (sendto(s, pkt, size, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
            say("ping %s seq %d: send: %s", ip, i, strerror(errno));
            sleep(1);
            continue;
        }
        while (poll(&pf, 1, 2000) > 0) {
            int n = recv(s, in, sizeof(in), 0);
            struct iphdr *iph = (struct iphdr *)in;
            struct icmphdr *r = (struct icmphdr *)(in + iph->ihl * 4);
            if (n > 0 && r->type == ICMP_ECHOREPLY && r->un.echo.id == htons(0x2b2)) {
                int same = n - iph->ihl * 4 == size && !memcmp((unsigned char *)r + 8, pkt + 8, size - 8);
                clock_gettime(CLOCK_MONOTONIC, &t1);
                say("reply from %s seq %d, %d bytes%s, %ld us", ip, ntohs(r->un.echo.sequence),
                    n - iph->ihl * 4, same ? "" : " DIFFERENT",
                    (t1.tv_sec - t0.tv_sec) * 1000000 + (t1.tv_nsec - t0.tv_nsec) / 1000);
                got += same;
                break;
            }
        }
        sleep(1);
    }
    close(s);
    say("ping %s, %d bytes: %d of %d answered", ip, size, got, count);
    return got;
}

static int
ping(const char *ip, int count)
{
    return ping_size(ip, count, 64);
}

/* A stream of PATTERN to the model's TCP sink, port 5001 */
static void
tcp_stream(const char *ip, long bytes)
{
    struct sockaddr_storage ss;
    socklen_t sl;
    struct timeval tv = { 10, 0 };
    struct timespec t0, t1;
    static unsigned char buf[65536];
    long sent = 0;
    int s, af = strchr(ip, ':') ? AF_INET6 : AF_INET;
    char tmp[16];

    memset(&ss, 0, sizeof(ss));
    if (af == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)&ss;
        a->sin_family = AF_INET;
        a->sin_port = htons(5001);
        inet_pton(AF_INET, ip, &a->sin_addr);
        sl = sizeof(*a);
    } else {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
        a->sin6_family = AF_INET6;
        a->sin6_port = htons(5001);
        inet_pton(AF_INET6, ip, &a->sin6_addr);
        sl = sizeof(*a);
    }
    s = socket(af, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (connect(s, (struct sockaddr *)&ss, sl)) {
        say("tcp %s: connect: %s", ip, strerror(errno));
        close(s);
        return;
    }
    while (sent < bytes) {
        int n = bytes - sent < (long)sizeof(buf) ? (int)(bytes - sent) : (int)sizeof(buf), w;
        for (int k = 0; k < n; k++)
            buf[k] = PATTERN((unsigned long)(sent + k));
        w = send(s, buf, n, 0);
        if (w <= 0) {
            say("tcp %s: send: %s", ip, strerror(errno));
            break;
        }
        sent += w;
    }
    shutdown(s, SHUT_WR);
    while (recv(s, tmp, sizeof(tmp), 0) > 0)
        ;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    close(s);
    say("tcp %s: %ld bytes sent in %ld ms", ip, sent,
        (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
}

/* ethtool's legacy offload switches: ETHTOOL_STSO, ETHTOOL_STXCSUM */
static void
offload(int s, const char *ifn, unsigned cmd, unsigned on, const char *what)
{
    struct ethtool_value v = { cmd, on };
    struct ifreq r;

    memset(&r, 0, sizeof(r));
    r.ifr_data = (void *)&v;
    if (ifreq_op(s, SIOCETHTOOL, ifn, &r))
        say("%s %s: %s", what, on ? "on" : "off", strerror(errno));
    else
        say("%s %s", what, on ? "on" : "off");
}

static void
wait_carrier(const char *ifn)
{
    char p[300], b[16] = "";
    int i;

    snprintf(p, sizeof(p), "/sys/class/net/%s/carrier", ifn);
    for (i = 0; i < 300; i++) {
        if (rdfile(p, b, sizeof(b)) > 0 && b[0] == '1')
            break;
        usleep(100000);
    }
    say("carrier %s after %d ms", b, i * 100);
}

static void
set_ip(int s, const char *ifn, const char *ip)
{
    struct ifreq r;
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;

    memset(&r, 0, sizeof(r));
    a->sin_family = AF_INET;
    inet_pton(AF_INET, ip, &a->sin_addr);
    if (ifreq_op(s, SIOCSIFADDR, ifn, &r))
        say("%s address: %s", ifn, strerror(errno));
    inet_pton(AF_INET, "255.255.255.0", &a->sin_addr);
    if (ifreq_op(s, SIOCSIFNETMASK, ifn, &r))
        say("%s netmask: %s", ifn, strerror(errno));
}

static void
set_mtu(int s, const char *ifn, int mtu)
{
    struct ifreq r;

    memset(&r, 0, sizeof(r));
    r.ifr_mtu = mtu;
    if (ifreq_op(s, SIOCSIFMTU, ifn, &r))
        say("%s MTU %d: %s", ifn, mtu, strerror(errno));
    else
        say("%s MTU %d", ifn, mtu);
}

static void
write_file(const char *p, const char *v)
{
    int fd = open(p, O_WRONLY);
    if (fd < 0 || write(fd, v, strlen(v)) < 0)
        say("%s: %s", p, strerror(errno));
    if (fd >= 0)
        close(fd);
}

/* The offload tests: TSO and checksums, jumbo frames, a VLAN, IPv6 */
static void
offload_tests(int s, const char *ifn)
{
    char p[300], vifn[IFNAMSIZ + 8];

    say("== TCP, MTU 1500, TSO and checksum offload on");
    tcp_stream("10.93.0.1", 2 << 20);
    offload(s, ifn, ETHTOOL_STSO, 0, "TSO");
    say("== TCP, TSO off");
    tcp_stream("10.93.0.1", 1 << 20);
    offload(s, ifn, ETHTOOL_STXCSUM, 0, "Tx checksum offload");
    say("== TCP, Tx checksums off");
    tcp_stream("10.93.0.1", 1 << 20);
    offload(s, ifn, ETHTOOL_STXCSUM, 1, "Tx checksum offload");
    offload(s, ifn, ETHTOOL_STSO, 1, "TSO");

    say("== MTU 9000");
    set_mtu(s, ifn, 9000);
    wait_carrier(ifn);
    set_ip(s, ifn, "10.93.0.50");
    sleep(1);
    ping_size("10.93.0.1", 3, 8980);
    tcp_stream("10.93.0.1", 4 << 20);
    set_mtu(s, ifn, 1500);
    wait_carrier(ifn);
    set_ip(s, ifn, "10.93.0.50");
    sleep(1);
    ping_size("10.93.0.1", 2, 1480);

    say("== VLAN 100");
    {
        struct vlan_ioctl_args v;
        memset(&v, 0, sizeof(v));
        v.cmd = ADD_VLAN_CMD;
        snprintf(v.device1, sizeof(v.device1), "%s", ifn);
        v.u.VID = 100;
        if (ioctl(s, SIOCSIFVLAN, &v))
            say("VLAN 100: %s", strerror(errno));
    }
    snprintf(vifn, sizeof(vifn), "%s.100", ifn);
    set_flags(s, vifn, 1);
    set_ip(s, vifn, "10.93.100.50");
    sleep(1);
    ping("10.93.100.1", 3);
    tcp_stream("10.93.100.1", 1 << 20);

    say("== IPv6");
    snprintf(p, sizeof(p), "/proc/sys/net/ipv6/conf/%s/accept_dad", ifn);
    write_file(p, "0");
    {
        struct { struct in6_addr addr; unsigned prefixlen; int ifindex; } r6;
        int s6 = socket(AF_INET6, SOCK_DGRAM, 0);
        memset(&r6, 0, sizeof(r6));
        inet_pton(AF_INET6, "fd00::50", &r6.addr);
        r6.prefixlen = 64;
        r6.ifindex = (int)if_nametoindex(ifn);
        if (s6 < 0 || ioctl(s6, SIOCSIFADDR, &r6))
            say("IPv6 address: %s", strerror(errno));
        if (s6 >= 0)
            close(s6);
    }
    sleep(2);
    tcp_stream("fd00::1", 1 << 20);
    offload(s, ifn, ETHTOOL_STSO, 0, "TSO");
    say("== IPv6, TSO off");
    tcp_stream("fd00::1", 256 << 10);
    offload(s, ifn, ETHTOOL_STSO, 1, "TSO");
}


static void
show(const char *path)
{
    char b[4096];
    if (rdfile(path, b, sizeof(b)) >= 0)
        say("%s: %s", path, b);
}

int
main(void)
{
    char order[4096], opts[512] = "", ifn[IFNAMSIZ] = "", p[300], b[256];
    struct ifreq r;
    struct sockaddr_in *a = (struct sockaddr_in *)&r.ifr_addr;
    DIR *d;
    struct dirent *e;
    int s, i;

    mount("proc", "/proc", "proc", 0, 0);
    mount("sysfs", "/sys", "sysfs", 0, 0);
    mount("devtmpfs", "/dev", "devtmpfs", 0, 0);

    rdfile("/lib/modules/bnx2x.opts", opts, sizeof(opts));
    if (rdfile("/lib/modules/order", order, sizeof(order)) > 0)
        for (char *m = strtok(order, "\n"); m; m = strtok(NULL, "\n"))
            load(m, strstr(m, "bnx2x") ? opts : "");

    for (i = 0; i < 100 && !*ifn; i++) {
        d = opendir("/sys/class/net");
        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.' && strcmp(e->d_name, "lo"))
                snprintf(ifn, sizeof(ifn), "%s", e->d_name);
        if (d)
            closedir(d);
        if (!*ifn)
            usleep(100000);
    }
    if (!*ifn) {
        say("no network interface");
        done();
    }
    snprintf(p, sizeof(p), "/sys/class/net/%s/address", ifn);
    rdfile(p, b, sizeof(b));
    say("interface %s, %s", ifn, b);

    s = socket(AF_INET, SOCK_DGRAM, 0);
    set_flags(s, "lo", 1);
    set_flags(s, ifn, 1);
    memset(&r, 0, sizeof(r));
    a->sin_family = AF_INET;
    inet_pton(AF_INET, "10.93.0.50", &a->sin_addr);
    if (ifreq_op(s, SIOCSIFADDR, ifn, &r))
        say("address: %s", strerror(errno));
    inet_pton(AF_INET, "255.255.255.0", &a->sin_addr);
    if (ifreq_op(s, SIOCSIFNETMASK, ifn, &r))
        say("netmask: %s", strerror(errno));

    snprintf(p, sizeof(p), "/sys/class/net/%s/carrier", ifn);
    for (i = 0; i < 300; i++) {
        if (rdfile(p, b, sizeof(b)) > 0 && b[0] == '1')
            break;
        usleep(100000);
    }
    say("carrier %s after %d ms", b, i * 100);
    snprintf(p, sizeof(p), "/sys/class/net/%s/speed", ifn);
    show(p);

    ping("10.93.0.1", 4);
    sleep(3);                   /* the model pings us too */
    offload_tests(s, ifn);

    snprintf(p, sizeof(p), "/sys/class/net/%s/statistics/rx_packets", ifn);
    show(p);
    snprintf(p, sizeof(p), "/sys/class/net/%s/statistics/tx_packets", ifn);
    show(p);
    {
        char irq[8192];
        if (rdfile("/proc/interrupts", irq, sizeof(irq)) > 0)
            for (char *l = strtok(irq, "\n"); l; l = strtok(NULL, "\n"))
                if (strstr(l, "bnx2x") || strstr(l, ifn))
                    say("irq: %s", l);
    }

    say("taking %s down", ifn);
    set_flags(s, ifn, 0);
    sleep(1);
    say("taking %s up again", ifn);
    set_flags(s, ifn, 1);
    memset(&r, 0, sizeof(r));
    a->sin_family = AF_INET;
    inet_pton(AF_INET, "10.93.0.50", &a->sin_addr);
    ifreq_op(s, SIOCSIFADDR, ifn, &r);
    snprintf(p, sizeof(p), "/sys/class/net/%s/carrier", ifn);
    for (i = 0; i < 300; i++) {
        if (rdfile(p, b, sizeof(b)) > 0 && b[0] == '1')
            break;
        usleep(100000);
    }
    say("carrier %s after %d ms", b, i * 100);
    ping("10.93.0.1", 2);
    set_flags(s, ifn, 0);
    sleep(1);
    if (syscall(SYS_delete_module, "bnx2x", O_NONBLOCK))
        say("rmmod bnx2x: %s", strerror(errno));
    else
        say("bnx2x removed");
    done();
    return 0;
}
