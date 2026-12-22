/* SPDX-License-Identifier: BSD-3-Clause
 * Single-peer DHCP for a Direct group. Only the authenticated radio data
 * path exchanges packets with this code. There is no UDP listener on the LAN.
 */
#ifndef AR9485_LEASE_H
#define AR9485_LEASE_H

#define AR_IP_OFFSET 32 /* MAC header followed by RFC 1042 SNAP */
#define AR_BOOTP_OFFSET (AR_IP_OFFSET + 28)
#define AR_LEASE_SIZE (AR_BOOTP_OFFSET + 300)

static __inline unsigned int ar_be16(const unsigned char *p)
{
    return (p[0] << 8) | p[1];
}

/* IPv4, no fragments or options. Validate both directions before they
 * cross the driver boundary. The caller verifies the link-layer peer. */
static __inline int ar_lease_packet(const unsigned char *f, unsigned int n, int reply)
{
    const unsigned char *ip, *b;
    if (n < AR_BOOTP_OFFSET + 244 || n > ARP2P_MAX ||
        memcmp(f + 24, "\xaa\xaa\3\0\0\0\x08\0", 8))
        return 0;
    ip = f + AR_IP_OFFSET;
    b = f + AR_BOOTP_OFFSET;
    return ip[0] == 0x45 && ip[9] == 17 && !(ar_be16(ip + 6) & 0xbfff) &&
           ar_be16(ip + 2) == n - AR_IP_OFFSET &&
           ar_be16(ip + 24) == n - AR_IP_OFFSET - 20 &&
           ar_be16(ip + 20) == (reply ? 67U : 68U) &&
           ar_be16(ip + 22) == (reply ? 68U : 67U) &&
           b[0] == (reply ? 2 : 1) && b[1] == 1 && b[2] == 6 &&
           !memcmp(b + 24, "\0\0\0\0", 4) &&
           !memcmp(b + 236, "\x63\x82\x53\x63", 4);
}

static __inline unsigned int ar_ip_sum(const unsigned char *p, unsigned int n,
                                      unsigned int sum)
{
    while (n >= 2)
    {
        sum += ar_be16(p);
        p += 2;
        n -= 2;
    }
    if (n)
        sum += *p << 8;
    while (sum >> 16)
        sum = (sum & 65535) + (sum >> 16);
    return 65535 - sum;
}

/* Offer the same single address as P2P IP Address Allocation. The group
 * has no default route, DNS server, relay or persistent lease database. */
static __inline int ar_lease_reply(const unsigned char *f, unsigned int n,
                                  const unsigned char *mac, const unsigned char *peer,
                                  const unsigned char *server, const unsigned char *client,
                                  unsigned char *out)
{
    const unsigned char *p, *end, *requested = NULL, *identifier = NULL, *b;
    const unsigned char *client_id = NULL;
    unsigned char *ip, *r, *option;
    unsigned int type = 0, len, sum, broadcast, id_len = 0;
    if (!ar_lease_packet(f, n, 0) || memcmp(f + 10, peer, 6) ||
        memcmp(server, client, 3) || !client[3] || client[3] == 255 ||
        client[3] == server[3])
        return 0;
    p = f + AR_IP_OFFSET;
    b = f + AR_BOOTP_OFFSET;
    if (memcmp(b + 28, peer, 6) ||
        (memcmp(p + 16, server, 4) && memcmp(p + 16, "\xff\xff\xff\xff", 4)) ||
        ar_ip_sum(p, 20, 0))
        return 0;
    len = ar_be16(p + 24);
    if (ar_be16(p + 26) && ar_ip_sum(p + 12, 8 + len, 17 + len))
        return 0;
    end = f + n;
    p = b + 240;
    while (p < end && *p != 255)
    {
        unsigned int code = *p++;
        if (!code)
            continue;
        if (p == end)
            return 0;
        len = *p++;
        if (len > (unsigned int)(end - p))
            return 0;
        if (code == 53)
        {
            if (len != 1 || type || (*p != 1 && *p != 3))
                return 0;
            type = *p;
        }
        else if (code == 54 || code == 50)
        {
            const unsigned char **field = code == 54 ? &identifier : &requested;
            if (len != 4 || *field)
                return 0;
            *field = p;
        }
        else if (code == 61)
        {
            if (client_id || len < 2 || len > 36)
                return 0;
            client_id = p;
            id_len = len;
        }
        p += len;
    }
    if (p == end || !type || (identifier && memcmp(identifier, server, 4)) ||
        (type == 3 && memcmp(requested ? requested : b + 12, client, 4)))
        return 0;
    broadcast = !!(b[10] & 0x80);
    memset(out, 0, AR_LEASE_SIZE);
    out[0] = 8;
    out[1] = 1; /* same input as nwifi, converted by ar_outbound */
    memcpy(out + 10, mac, 6);
    if (broadcast)
        memset(out + 16, 255, 6);
    else
        memcpy(out + 16, peer, 6);
    memcpy(out + 24, f + 24, 8);
    ip = out + AR_IP_OFFSET;
    ip[0] = 0x45;
    len = AR_LEASE_SIZE - AR_IP_OFFSET;
    ip[2] = (unsigned char)(len >> 8);
    ip[3] = (unsigned char)len;
    ip[8] = 64;
    ip[9] = 17;
    memcpy(ip + 12, server, 4);
    if (broadcast)
        memset(ip + 16, 255, 4);
    else
        memcpy(ip + 16, client, 4);
    sum = ar_ip_sum(ip, 20, 0);
    ip[10] = (unsigned char)(sum >> 8);
    ip[11] = (unsigned char)sum;
    ip[21] = 67;
    ip[23] = 68;
    len -= 20;
    ip[24] = (unsigned char)(len >> 8);
    ip[25] = (unsigned char)len;
    r = out + AR_BOOTP_OFFSET;
    r[0] = 2;
    r[1] = 1;
    r[2] = 6;
    memcpy(r + 4, b + 4, 4);
    r[10] = (unsigned char)(b[10] & 128);
    memcpy(r + 16, client, 4);
    memcpy(r + 28, peer, 6);
    memcpy(r + 236, b + 236, 4);
    option = r + 240;
    option[0] = 53;
    option[1] = 1;
    option[2] = type == 1 ? 2 : 5;
    option[3] = 54;
    option[4] = 4;
    memcpy(option + 5, server, 4);
    /* /24 subnet and a one-hour lease, valid only for this association. */
    memcpy(option + 9, "\1\4\xff\xff\xff\0\x33\4\0\0\x0e\x10", 12);
    option += 21;
    if (client_id)
    {
        *option++ = 61;
        *option++ = (unsigned char)id_len;
        memcpy(option, client_id, id_len);
        option += id_len;
    }
    *option = 255;
    return 1;
}
#endif
