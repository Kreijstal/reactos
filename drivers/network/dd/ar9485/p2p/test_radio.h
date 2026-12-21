/* SPDX-License-Identifier: BSD-3-Clause
 * Test-only radio. Same-channel delivery between two local supplicants.
 * Secrets stay in their own process. Only on-air packets enter the mail slots.
 */
#include "test_lease.h"
static HANDLE air, outbound;
static char other[64];
static int unit;
static struct ar_message completions[TX_LIMIT];
static unsigned int head, tail;

static int radio_open(struct direct *d, const char *name)
{
    char slot[64];
    if (!strcmp(name, "tx"))
        unit = 1;
    else if (!strcmp(name, "rx"))
        unit = 2;
    else
        return -1;
    os_snprintf(slot, sizeof(slot), "\\\\.\\mailslot\\ar9485-%d", unit);
    os_snprintf(other, sizeof(other), "\\\\.\\mailslot\\ar9485-%d", 3-unit);
    air = CreateMailslotA(slot, sizeof(struct ar_message), 0, NULL);
    outbound = INVALID_HANDLE_VALUE;
    return air == INVALID_HANDLE_VALUE ? -1 : 0;
}

static void radio_close(struct direct *d)
{
    if (outbound != INVALID_HANDLE_VALUE)
        CloseHandle(outbound);
    CloseHandle(air);
}

static int exchange(struct direct *d, struct ar_message *m)
{
    DWORD n, count;
    static u8 installed[4], peer[6];
    static int discover;
    static struct ar_message beacon;
    static DWORD last;
    if (m->op == AR_OPEN) {
        m->peer[0] = 2;
        m->peer[5] = unit;
    } else if (m->op == AR_POLL) {
        if (discover && d->address_ready) {
            discover = 0;
            m->freq = d->freq;
            m->op = AR_LEASE_REQUEST;
            m->size = AR_LEASE_SIZE;
            ar_discover(m->bytes, peer);
            return 1;
        }
        if (beacon.size && GetTickCount() - last >= 100) {
            last = GetTickCount();
            exchange(d, &beacon);
        }
        if (tail != head) {
            *m = completions[tail++ % TX_LIMIT];
            return 1;
        }
        while (GetMailslotInfo(air, NULL, NULL, &count, NULL) && count) {
            if (!ReadFile(air, m, sizeof(*m), &n, NULL) || n < ARP2P_HEADER ||
                m->size != n - ARP2P_HEADER || m->freq != d->freq || m->size < 24)
                continue;
            if (!(m->bytes[4] & 1) && memcmp(m->bytes + 4, d->mac, 6))
                continue;
            if (m->bytes[0] == 8) {
                if (!ar_peer(peer) || !ar_inbound(m->bytes, m->size, d->role == AR_OWNER,
                                                  d->mac, peer))
                    continue;
                m->id = !!m->value;
            }
            m->op = AR_RX;
            m->value = -40;
            return 1;
        }
    } else if (m->op == AR_BEACON) {
        beacon = *m;
        beacon.op = AR_TRANSMIT;
        beacon.freq = d->freq;
        beacon.id = 0;
    } else if (m->op == AR_TUNE) {
        beacon.size = 0;
        discover = 0;
        memcpy(peer, m->peer, 6);
        memset(installed, 0, sizeof(installed));
    } else if (m->op == AR_KEY) {
        if (m->id > 3 || (m->size && m->size != 16))
            return -1;
        if (m->size && !m->id && memcmp(peer, m->peer, 6))
            return -1;
        installed[m->id] = !!m->size;
    } else if (m->op == AR_PORT) {
        if (!m->value) {
            discover = 0;
            if (d->role == AR_OWNER && !installed[0])
                memcpy(peer, m->peer, 6);
            return 0;
        }
        if (!installed[0] || !(installed[1] || installed[2] || installed[3]) ||
            memcmp(peer, m->peer, 6))
            return -1;
        fprintf(stderr, "TEST: authorized with CCMP PTK and GTK\n");
        discover = d->role == AR_OWNER;
    } else if (m->op == AR_LEASE_REPLY) {
        const u8 *b = m->bytes + AR_BOOTP_OFFSET;
        if (d->role != AR_OWNER || !ar_lease_packet(m->bytes, m->size, 1) ||
            os_memcmp(b + 28, peer, 6) || os_memcmp(b + 16, "\xc0\xa8\x31\2", 4) ||
            b[242] != 2)
            return -1;
        fprintf(stderr, "TEST: DHCP offer\n");
    } else if (m->op == AR_TRANSMIT) {
        int sent;
        if (!ar_mgmt(m->bytes, m->size) && !(m->bytes[0] == 8 &&
            !memcmp(peer, m->bytes + 4, 6) && (!m->value || installed[0]) &&
            m->size >= 36 && ar_eapol(m->bytes + 24, m->size - 24)))
            return -1;
        if (outbound == INVALID_HANDLE_VALUE)
            outbound = CreateFileA(other, GENERIC_WRITE, FILE_SHARE_READ,
                                   NULL, OPEN_EXISTING, 0, NULL);
        sent = outbound != INVALID_HANDLE_VALUE &&
               WriteFile(outbound, m, ARP2P_HEADER + m->size, &n, NULL);
        if (m->id) {
            struct ar_message *r = &completions[head++ % TX_LIMIT];
            r->op = AR_TX_RESULT;
            r->value = sent;
            r->id = m->id;
        }
    }
    return 0;
}
