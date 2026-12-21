/* SPDX-License-Identifier: BSD-3-Clause
 * Unit tests for the exact MPDU transformations used by the miniport.
 * The byte arrays model the buffers at the hardware crypto boundary.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "transport.h"
#include "frames.h"
#include "lease.h"
#include "test_lease.h"

static const unsigned char go[6] = {2,0,0,0,0,1};
static const unsigned char sta[6] = {2,0,0,0,0,2};
static const unsigned char foreign[6] = {2,0,0,0,0,3};
static const unsigned char bc[6] = {255,255,255,255,255,255};
static const unsigned char data[12] = {0xaa,0xaa,3,0,0,0,8,6,0,1,8,0};
static unsigned char keys[4] = {1,1,0,0};
static unsigned long long counters[4][17];

static void frame(unsigned char *p, const unsigned char *src, const unsigned char *dst)
{
    memset(p, 0, 64);
    p[0] = 8;
    p[1] = 1;
    memcpy(p + 10, src, 6);
    memcpy(p + 16, dst, 6);
    memcpy(p + 24, data, sizeof(data));
}

static void transfer(int owner, int multicast)
{
    unsigned char f[64], copy[64];
    const unsigned char *src = owner ? go : sta, *dst = owner ? sta : go;
    unsigned int key = owner && multicast;
    unsigned long long pn = 0x010203040506ULL + owner * 2 + multicast;

    frame(f, src, multicast ? bc : dst);
    assert(ar_outbound(f, 36, owner, src, dst));
    assert(f[1] == (owner ? 2 : 1));
    assert(!memcmp(f + 4, key ? bc : dst, 6));
    assert(!memcmp(f + 10, src, 6));
    assert(!memcmp(f + 16, owner ? go : (multicast ? bc : go), 6));
    assert(ar_ccmp(f, 36, key, pn));
    assert(ar_pn(f + 24) == pn);
    assert(!ar_inbound(f, 52, !owner, dst, foreign));
    assert(!ar_inbound(f, 52, owner, dst, src));
    assert(ar_inbound(f, 52, !owner, dst, src));
    assert(!memcmp(f + 4, multicast ? bc : dst, 6));
    assert(!memcmp(f + 16, src, 6));
    assert(!ar_unwrap(f, 52, !key, 1, keys, counters));
    if (!key)
        assert(!ar_unwrap(f, 52, 0, 0, keys, counters));
    memcpy(copy, f, sizeof(copy));
    assert(ar_unwrap(f, 52, key, !key, keys, counters) == 36);
    assert(!memcmp(f + 24, data, sizeof(data)));
    assert(!ar_unwrap(copy, 52, key, !key, keys, counters));
}

static void leases(void)
{
    unsigned char f[AR_LEASE_SIZE], out[AR_LEASE_SIZE];
    unsigned char *b = f + AR_BOOTP_OFFSET, *r = out + AR_BOOTP_OFFSET;
    unsigned char *ip = f + AR_IP_OFFSET;
    const unsigned char server[] = {192, 168, 49, 1};
    const unsigned char client[] = {192, 168, 49, 2};
    unsigned int n;
    ar_discover(f, sta);
    for (n = 0; n < sizeof(f); ++n)
        assert(!ar_lease_reply(f, n, go, sta, server, client, out));
    assert(!ar_lease_reply(f, sizeof(f), go, foreign, server, client, out));
    assert(ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    assert(ar_lease_packet(out, sizeof(out), 1));
    assert(!ar_ip_sum(out + AR_IP_OFFSET, 20, 0));
    assert(!memcmp(r + 4, b + 4, 4) && !memcmp(r + 16, client, 4));
    assert(!memcmp(out + 16, bc, 6) && !memcmp(r + 245, server, 4));
    assert(r[242] == 2 && ar_outbound(out, sizeof(out), 1, go, sta));
    b[10] = 0;
    b[242] = 3;
    b[243] = 50;
    b[244] = 4;
    memcpy(b + 245, client, 4);
    b[249] = 54;
    b[250] = 4;
    memcpy(b + 251, server, 4);
    b[255] = 61;
    b[256] = 7;
    b[257] = 1;
    memcpy(b + 258, sta, 6);
    b[264] = 255;
    assert(ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    assert(r[242] == 5 && !memcmp(out + 16, sta, 6));
    assert(!memcmp(r + 261, b + 255, 10));
    b[254] ^= 1;
    assert(!ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    b[254] ^= 1;
    b[248] ^= 1;
    assert(!ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    b[248] ^= 1;
    b[256] = 255;
    assert(!ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    b[243] = 255;
    memcpy(b + 12, client, 4);
    assert(ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    ip[26] = 1;
    assert(!ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    ip[26] = 0;
    ip[10] ^= 1;
    assert(!ar_lease_reply(f, sizeof(f), go, sta, server, client, out));
    puts("PASS Direct DHCP discovery, request, renewal, peer checks and invalid packets");
}

int main(void)
{
    unsigned char f[ARP2P_MAX + 8], copy[64];
    unsigned int n;
    assert(ARP2P_HEADER == 40);
    assert(ar_freq(2412) && ar_freq(2437) && ar_freq(2462));
    assert(!ar_freq(2407) && !ar_freq(2413) && !ar_freq(2467) && !ar_freq(5180));
    assert(ar_peer(sta) && !ar_peer(bc) && !ar_peer((const unsigned char[6]){0}));
    transfer(0, 0);
    transfer(0, 1);
    transfer(1, 0);
    transfer(1, 1);
    frame(f, go, foreign);
    assert(!ar_outbound(f, 36, 1, go, sta));
    frame(f, sta, go);
    f[30] = 0x88;
    f[31] = 0x8e;
    assert(ar_eapol(f + 24, 12));
    assert(!ar_outbound(f, 36, 0, sta, go));
    frame(f, sta, go);
    assert(ar_outbound(f, 36, 0, sta, go));
    assert(!ar_ccmp(f, 36, 0, 0));
    assert(!ar_ccmp(f, 36, 0, 1ULL << 48));
    assert(!ar_ccmp(f, 36, 4, 1));
    assert(!ar_ccmp(f, ARP2P_MAX + 1, 0, 1));
    assert(ar_ccmp(f, 36, 0, 19));
    memmove(f + 28, f + 24, 28);
    f[0] = 0x88;
    f[24] = 0x85;
    assert(!ar_inbound(f, 56, 1, go, sta)); /* A-MSDU */
    f[24] = 5;
    for (n = 0; n < 52; ++n)
        assert(!ar_unwrap(f, n, 0, 1, keys, counters));
    assert(ar_inbound(f, 56, 1, go, sta));
    memcpy(copy, f, sizeof(copy));
    counters[0][5] = 19;
    assert(!ar_unwrap(f, 56, 0, 1, keys, counters));
    f[24] = 6;
    assert(ar_unwrap(f, 56, 0, 1, keys, counters) == 36);
    assert(!memcmp(f + 24, data, sizeof(data)));
    copy[31] = 0xa0;
    assert(!ar_unwrap(copy, 56, 1, 1, keys, counters)); /* absent GTK */
    copy[31] = 0;
    assert(!ar_unwrap(copy, 56, 0, 1, keys, counters));
    memset(f, 0, sizeof(f));
    f[0] = 0xd0;
    f[24] = 4;
    assert(ar_mgmt(f, 26) && !ar_mgmt(f, 25) && !ar_mgmt(f, ARP2P_MAX + 1));
    f[22] = 1;
    assert(!ar_mgmt(f, 26));
    f[22] = 0;
    f[0] = 0x80;
    assert(ar_mgmt(f, 36) && !ar_mgmt(f, 35));
    puts("PASS AR9485 Direct frame directions, addresses, CCMP, replay, QoS and bounds");
    leases();
    return 0;
}
