/* SPDX-License-Identifier: BSD-3-Clause
 * Peer DHCPDISCOVER fixture for the host tests and test-only radio.
 */
static void ar_discover(unsigned char *f, const unsigned char *peer)
{
    unsigned char *ip = f + AR_IP_OFFSET, *b = f + AR_BOOTP_OFFSET;
    unsigned int sum;
    memset(f, 0, AR_LEASE_SIZE);
    f[0] = 8;
    f[1] = 2;
    memset(f + 4, 255, 6);
    memcpy(f + 10, peer, 6);
    memcpy(f + 16, peer, 6);
    memcpy(f + 24, "\xaa\xaa\3\0\0\0\x08\0", 8);
    ip[0] = 0x45;
    ip[2] = 1;
    ip[3] = 72;
    ip[8] = 64;
    ip[9] = 17;
    memset(ip + 16, 255, 4);
    sum = ar_ip_sum(ip, 20, 0);
    ip[10] = (unsigned char)(sum >> 8);
    ip[11] = (unsigned char)sum;
    ip[21] = 68;
    ip[23] = 67;
    ip[24] = 1;
    ip[25] = 52;
    memcpy(b, "\1\1\6\0\xde\xad\xbe\xef", 8);
    b[10] = 128;
    memcpy(b + 28, peer, 6);
    memcpy(b + 236, "\x63\x82\x53\x63\x35\1\1\xff", 8);
}
