/* SPDX-License-Identifier: BSD-3-Clause
 * One P2P peer, one channel. nwifi uses three-address station frames;
 * the GO reverses the distribution-system direction at the MAC boundary.
 * Include string.h and transport.h first.
 */
#ifndef AR9485_P2P_FRAMES_H
#define AR9485_P2P_FRAMES_H

static __inline int ar_freq(unsigned int freq)
{
    return freq >= 2412 && freq <= 2462 && (freq - 2412) % 5 == 0;
}

static __inline int ar_peer(const unsigned char *addr)
{
    return !(addr[0] & 1) && memcmp(addr, "\0\0\0\0\0\0", 6);
}

static __inline int ar_eapol(const unsigned char *p, unsigned int n)
{
    return n >= 12 && !memcmp(p, "\xaa\xaa\x03\0\0\0\x88\x8e", 8);
}

static __inline int ar_mgmt(const unsigned char *p, unsigned int n)
{
    if (n < 24 || n > ARP2P_MAX || (p[1] & 0x47) || (p[22] & 15))
        return 0;
    switch (p[0])
    {
        case 0x00: return n >= 28; /* association */
        case 0x10: case 0x30: case 0xb0: return n >= 30;
        case 0x20: return n >= 34;
        case 0x40: return n >= 26;
        case 0x50: case 0x80: return n >= 36;
        case 0xa0: case 0xc0: return n >= 26;
        case 0xd0: return n >= 26 && (p[24] == 4 || p[24] == 127);
    }
    return 0;
}

/* EAPOL is supplied separately by the supplicant, never by TCP/IP. */
static __inline int ar_outbound(unsigned char *p, unsigned int n, int owner,
                                const unsigned char *mac, const unsigned char *peer)
{
    if (n < 32 || n > ARP2P_MAX || p[0] != 8 || p[1] != 1 || memcmp(p + 10, mac, 6) ||
        ar_eapol(p + 24, n - 24))
        return 0;
    if (owner)
    {
        if (!(p[16] & 1) && memcmp(p + 16, peer, 6))
            return 0;
        p[1] = 2;
        memcpy(p + 4, p + 16, 6);
        memcpy(p + 16, mac, 6);
    }
    else
        memcpy(p + 4, peer, 6);
    return 1;
}

static __inline int ar_inbound(unsigned char *p, unsigned int n, int owner,
                               const unsigned char *mac, const unsigned char *peer)
{
    if (n < 24 || n > ARP2P_MAX || (p[0] != 8 && p[0] != 0x88) || (p[1] & 0x87) != (owner ? 1 : 2) ||
        (p[22] & 15) || memcmp(p + 10, peer, 6) ||
        ((owner || !(p[4] & 1)) && memcmp(p + 4, mac, 6)))
        return 0;
    /* AR9xxx DMA pads the 26-byte QoS header to a four-byte boundary.
     * Do not interpret A-MSDU contents as a single MSDU. */
    if (p[0] == 0x88 && (n < 28 || (p[24] & 0x80)))
        return 0;
    if (owner)
    {
        if (!(p[16] & 1) && memcmp(p + 16, mac, 6))
            return 0;
        memcpy(p + 4, p + 16, 6);
        memcpy(p + 16, peer, 6);
    }
    return 1;
}

static __inline int ar_ccmp(unsigned char *p, unsigned int length, unsigned int key,
                           unsigned long long pn)
{
    if (length < 24 || length > ARP2P_MAX || key > 3 || !pn || pn >> 48)
        return 0;
    memmove(p + 32, p + 24, length - 24);
    p[1] |= 0x40;
    p[24] = (unsigned char)pn;
    p[25] = (unsigned char)(pn >> 8);
    p[26] = 0;
    p[27] = (unsigned char)(0x20 | (key << 6));
    p[28] = (unsigned char)(pn >> 16);
    p[29] = (unsigned char)(pn >> 24);
    p[30] = (unsigned char)(pn >> 32);
    p[31] = (unsigned char)(pn >> 40);
    return 1;
}

static __inline unsigned long long ar_pn(const unsigned char *p)
{
    return p[0] | ((unsigned long long)p[1] << 8) | ((unsigned long long)p[4] << 16) |
           ((unsigned long long)p[5] << 24) | ((unsigned long long)p[6] << 32) |
           ((unsigned long long)p[7] << 40);
}

/* The hardware checks the MIC. Check the key and per-TID packet number
 * before stripping the CCMP header and the eight-byte MIC. Non-QoS
 * packets have their own replay counter in slot 16. */
static __inline unsigned int ar_unwrap(unsigned char *p, unsigned int n,
                                      int group, int pairwise_hit,
                                      const unsigned char installed[4],
                                      unsigned long long counters[4][17])
{
    unsigned int offset, tid, key;
    unsigned long long pn;
    if (n < 24 || n > ARP2P_MAX || (p[0] != 8 && p[0] != 0x88))
        return 0;
    offset = p[0] == 8 ? 24 : 28;
    if (n < offset + 24 || !(p[1] & 0x40) || p[offset + 2] ||
        (p[offset + 3] & 0x3f) != 0x20)
        return 0;
    key = p[offset + 3] >> 6;
    if (!installed[key] || !!key != group || (!group && !pairwise_hit))
        return 0;
    tid = p[0] == 8 ? 16 : p[24] & 15;
    pn = ar_pn(p + offset);
    if (pn <= counters[key][tid])
        return 0;
    counters[key][tid] = pn;
    n -= offset + 16;
    memmove(p + 24, p + offset + 8, n);
    return n + 24;
}

#endif
