/* SPDX-License-Identifier: BSD-3-Clause
 * P2P IP Address Allocation. Set an address on the radio's own interface
 * only. Do not add a default route or alter DNS or persistent settings.
 */
#ifndef AR9485_ADDRESS_H
#define AR9485_ADDRESS_H

static int group_address(struct direct *d, u8 *ip)
{
    struct wpa_supplicant *s = d->ctx;
    if (d->role == AR_OWNER) {
        os_memcpy(ip, s->conf->ip_addr_go, 4);
        os_memcpy(ip + 4, s->conf->ip_addr_mask, 4);
    } else if (wpa_sm_get_p2p_ip_addr(s->wpa, ip)) {
        return 0; /* The peer uses normal DHCP. */
    }
    /* Only accept a private /24 from a peer. */
    return ((ip[0] == 192 && ip[1] == 168) || ip[0] == 10 ||
            (ip[0] == 172 && (ip[1] & 240) == 16)) && ip[3] && ip[3] != 255 &&
           !os_memcmp(ip + 4, "\xff\xff\xff\0", 4);
}

#ifndef AR9485_TEST_RADIO
static DWORD radio_index(const u8 *mac)
{
    DWORD result = 0, i, size = 0;
    MIB_IFTABLE *t;
    if (GetIfTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return 0;
    t = os_malloc(size);
    if (t && !GetIfTable(t, &size, FALSE)) {
        for (i = 0; i < t->dwNumEntries; ++i) {
            MIB_IFROW *r = &t->table[i];
            if (r->dwPhysAddrLen == 6 && !os_memcmp(r->bPhysAddr, mac, 6)) {
                if (result) {
                    result = 0;
                    break;
                }
                result = r->dwIndex;
            }
        }
    }
    os_free(t);
    return result;
}

static int address_change(struct direct *d, const u8 *ip)
{
    DWORD size = 0, i, idx = radio_index(d->mac), addr = 0, mask = 0;
    MIB_IPADDRTABLE *t;
    int result = -1;
    if (!idx || GetIpAddrTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return -1;
    t = os_malloc(size);
    if (!t || GetIpAddrTable(t, &size, FALSE))
        goto out;
    if (ip) {
        os_memcpy(&addr, ip, 4);
        os_memcpy(&mask, ip + 4, 4);
    }
    for (i = 0; i < t->dwNumEntries; ++i) {
        MIB_IPADDRROW *r = &t->table[i];
        if (!ip) {
            /* ReactOS identifies an address by interface index. Do not
             * remove a replacement address installed by someone else. */
            if (r->dwIndex == idx && r->dwAddr == d->active_addr &&
                r->dwMask == htonl(0xffffff00U)) {
                result = DeleteIPAddress(d->nte) ? -1 : 0;
                goto out;
            }
        } else if (r->dwAddr) {
            if (r->dwIndex == idx) {
                if (r->dwAddr == addr && r->dwMask == mask)
                    result = 0;
                goto out;
            }
            if (r->dwMask && !((r->dwAddr ^ addr) & r->dwMask & mask))
                goto out;
        }
    }
    if (ip) {
        ULONG instance;
        if (!AddIPAddress(addr, mask, idx, &d->nte, &instance)) {
            d->active_addr = addr;
            result = 0;
        }
    }
out:
    os_free(t);
    return result;
}
#endif

static void release_address(struct direct *d)
{
#ifndef AR9485_TEST_RADIO
    if (d->active_addr)
        address_change(d, NULL);
#endif
    d->active_addr = 0;
    d->address_ready = 0;
}

static void assign_address(struct direct *d)
{
    u8 ip[12] = {0};
    if (d->address_ready || !group_address(d, ip))
        return;
#ifdef AR9485_TEST_RADIO
    fprintf(stderr, "TEST: allocated %u.%u.%u.%u\n", ip[0], ip[1], ip[2], ip[3]);
#else
    if (address_change(d, ip)) {
        wpa_printf(MSG_WARNING, "AR9485: could not safely assign the group IPv4 address");
        return;
    }
    wpa_printf(MSG_INFO, "AR9485: group IPv4 %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
#endif
    d->address_ready = 1;
}
#endif
