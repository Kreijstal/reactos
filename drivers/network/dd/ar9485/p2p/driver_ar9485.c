/*
 * SPDX-License-Identifier: BSD-3-Clause
 * ReactOS AR9485 driver for upstream wpa_supplicant. The existing P2P,
 * WPS, hostapd and RSN state machines run unchanged in user mode.
 */
#include "includes.h"
#include <winioctl.h>
#include <iphlpapi.h>
#include "common.h"
#include "eloop.h"
#include "common/ieee802_11_defs.h"
#include "driver.h"
#include "rsn_supp/wpa.h"
#include "../../wpa_supplicant/config.h"
#include "../../wpa_supplicant/wpa_supplicant_i.h"
#include "transport.h"
#include "frames.h"
#include "lease.h"

#define SCAN_LIMIT 64
#define TX_LIMIT 16
#define ASSOC_TIMEOUT 350

/* P2P forbids CCK. The basic OFDM rates are 6, 12 and 24 Mbit/s. */
static const u8 rates[] = { 1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108 };
static const u8 broadcast[6] = { 255, 255, 255, 255, 255, 255 };
enum phase { IDLE, AUTH, ASSOC, LINK };

struct pending {
    unsigned int cookie;
    DWORD start;
    size_t size;
    u8 frame[ARP2P_MAX];
};

struct direct {
    HANDLE handle;
    ULONG active_addr, nte;
    void *ctx;
    u8 mac[6], bssid[6], peer[6], ssid[32];
    size_t ssid_len;
    unsigned int role, freq, cookie;
    int report, roc, address_ready;
    unsigned int remain;
    struct pending pending[TX_LIMIT];

    struct wpa_scan_results *results;
    u8 have_probe[SCAN_LIMIT];
    unsigned int channels[11], next, count;
    u8 probe[ARP2P_MAX];
    size_t probe_len;
    enum phase phase;
    u8 request[ARP2P_MAX];
    size_t request_len;
    unsigned int attempts;
};

#include "address.h"

static void poll_radio(void *ctx, void *arg);
static void scan_next(void *ctx, void *arg);
static void join_send(void *ctx, void *arg);
static void roc_start(void *ctx, void *arg);
static void roc_end(void *ctx, void *arg);

#ifdef AR9485_TEST_RADIO
#include "test_radio.h"
#else
static int exchange(struct direct *d, struct ar_message *m)
{
    DWORD n = 0;
    unsigned int op = m->op;
    m->version = ARP2P_VERSION;
    if (!DeviceIoControl(d->handle, ARP2P_CONTROL, m, ARP2P_HEADER + m->size,
                         m, sizeof(*m), &n, NULL)) {
        wpa_printf(MSG_ERROR, "AR9485: operation %u failed (%lu)", op, GetLastError());
        return -1;
    }
    if (op == AR_POLL && !n)
        return 0;
    if ((op == AR_POLL || op == AR_OPEN || op == AR_GET_SEQUENCE) &&
        (n < ARP2P_HEADER || m->version != ARP2P_VERSION ||
         m->size != n - ARP2P_HEADER || n > sizeof(*m)))
        return -1;
    return op == AR_POLL ? 1 : 0;
}

static int radio_open(struct direct *d, const char *name)
{
    if (os_strcmp(name, "ar9485"))
        return -1;
    d->handle = CreateFileA("\\\\.\\AR9485Direct", GENERIC_READ | GENERIC_WRITE,
                            0, NULL, OPEN_EXISTING, 0, NULL);
    return d->handle == INVALID_HANDLE_VALUE ? -1 : 0;
}

static void radio_close(struct direct *d)
{
    CloseHandle(d->handle);
}
#endif

static int tune(struct direct *d, unsigned int role, unsigned int freq, const u8 *peer)
{
    struct ar_message m = { .op = AR_TUNE, .role = role, .freq = freq };
    if (!ar_freq(freq))
        return -1;
    if (d->role == role && d->freq == freq &&
        (!peer || !os_memcmp(peer, d->bssid, 6)))
        return 0;
    if (peer)
        os_memcpy(m.peer, peer, 6);
    if (exchange(d, &m))
        return -1;
    release_address(d);
    d->freq = freq;
    d->role = role;
    d->phase = IDLE;
    os_memset(d->peer, 0, 6);
    if (role == AR_OWNER)
        os_memcpy(d->bssid, d->mac, 6);
    else if (role == AR_CLIENT)
        os_memcpy(d->bssid, peer, 6);
    else
        os_memset(d->bssid, 0, 6);
    return 0;
}

static void *direct_init(void *ctx, const char *name)
{
    struct direct *d = os_zalloc(sizeof(*d));
    struct ar_message m = { .op = AR_OPEN };
    if (!d)
        return NULL;
    if (radio_open(d, name)) {
        wpa_printf(MSG_ERROR, "AR9485: cannot open Direct control device");
        os_free(d);
        return NULL;
    }
    if (exchange(d, &m) || !ar_peer(m.peer)) {
        radio_close(d);
        os_free(d);
        return NULL;
    }
    d->ctx = ctx;
    d->role = AR_DEVICE;
    d->freq = 2437;
    os_memcpy(d->mac, m.peer, 6);
    eloop_register_timeout(0, 5000, poll_radio, d, NULL);
    return d;
}

static void direct_deinit(void *priv)
{
    struct direct *d = priv;
    eloop_cancel_timeout(poll_radio, d, NULL);
    eloop_cancel_timeout(scan_next, d, NULL);
    eloop_cancel_timeout(join_send, d, NULL);
    eloop_cancel_timeout(roc_start, d, NULL);
    eloop_cancel_timeout(roc_end, d, NULL);
    wpa_scan_results_free(d->results);
    release_address(d);
    radio_close(d);
    bin_clear_free(d, sizeof(*d));
}

static int get_capa(void *priv, struct wpa_driver_capa *cap)
{
    os_memset(cap, 0, sizeof(*cap));
    cap->key_mgmt = WPA_DRIVER_CAPA_KEY_MGMT_WPA2_PSK;
    cap->enc = WPA_DRIVER_CAPA_ENC_CCMP;
    cap->auth = WPA_DRIVER_AUTH_OPEN;
    cap->flags = WPA_DRIVER_FLAGS_P2P_CAPABLE | WPA_DRIVER_FLAGS_AP |
                 WPA_DRIVER_FLAGS_AP_MLME | WPA_DRIVER_FLAGS_CONTROL_PORT;
    cap->flags2 = WPA_DRIVER_FLAGS2_CONTROL_PORT_RX | WPA_DRIVER_FLAGS2_AP_SME;
    cap->max_remain_on_chan = 5000;
    cap->max_scan_ssids = 1;
    /* A zero limit silently suppresses the WPS and P2P probe IEs during
     * provisioning. Reserve the MAC header, maximal SSID and rate set. */
    cap->max_probe_req_ie_len = ARP2P_MAX - 58 - sizeof(rates);
    cap->max_stations = 1;
    return 0;
}

static struct hostapd_hw_modes *
get_modes(void *priv, u16 *num, u16 *flags, u8 *dfs, char *alpha2, size_t len)
{
    struct hostapd_hw_modes *m = os_zalloc(sizeof(*m));
    int i;
    if (!m)
        return NULL;
    *num = 1;
    *flags = 0;
    if (dfs)
        *dfs = 0;
    if (alpha2 && len >= 3)
        os_strlcpy(alpha2, "00", len);
    m->mode = HOSTAPD_MODE_IEEE80211G;
    m->num_channels = 11;
    m->num_rates = 8;
    m->channels = os_calloc(m->num_channels, sizeof(*m->channels));
    m->rates = os_calloc(m->num_rates, sizeof(*m->rates));
    if (!m->channels || !m->rates) {
        os_free(m->rates);
        os_free(m->channels);
        os_free(m);
        return NULL;
    }
    for (i = 0; i < m->num_channels; ++i) {
        m->channels[i].chan = i + 1;
        m->channels[i].freq = 2412 + 5 * i;
        m->channels[i].allowed_bw = HOSTAPD_CHAN_WIDTH_20;
    }
    for (i = 0; i < m->num_rates; ++i)
        m->rates[i] = (rates[i + 2] & 127) * 5;
    return m;
}

static const u8 *get_mac(void *priv)
{
    return ((struct direct *)priv)->mac;
}

static int get_bssid(void *priv, u8 *bssid)
{
    struct direct *d = priv;
    if (d->phase != LINK && d->role != AR_OWNER)
        return -1;
    os_memcpy(bssid, d->bssid, 6);
    return 0;
}

static int get_ssid(void *priv, u8 *ssid)
{
    struct direct *d = priv;
    if (d->phase != LINK && d->role != AR_OWNER)
        return -1;
    os_memcpy(ssid, d->ssid, d->ssid_len);
    return d->ssid_len;
}

static void header(struct direct *d, u8 *p, u8 subtype, const u8 *dst, const u8 *bss)
{
    os_memset(p, 0, 24);
    p[0] = subtype;
    os_memcpy(p + 4, dst, 6);
    os_memcpy(p + 10, d->mac, 6);
    os_memcpy(p + 16, bss, 6);
}

/* Keep the actual packet until the DMA completion, including the dialog
 * token matched by P2P. Submitting a descriptor does not imply an ACK. */
static int transmit(struct direct *d, const u8 *p, size_t n, int status)
{
    struct ar_message m = { .op = AR_TRANSMIT, .freq = d->freq };
    struct pending *tx = NULL;
    unsigned int i;
    if (n > ARP2P_MAX || n < 24)
        return -1;
    if (status) {
        for (i = 0; i < TX_LIMIT; ++i)
            if (!d->pending[i].cookie) {
                tx = &d->pending[i];
                break;
            }
        if (!tx)
            return -1;
        if (++d->cookie == 0)
            ++d->cookie;
        m.id = d->cookie;
    }
    os_memcpy(m.bytes, p, n);
    m.size = n;
    if (exchange(d, &m))
        return -1;
    if (tx) {
        tx->cookie = d->cookie;
        tx->start = GetTickCount();
        tx->size = n;
        os_memcpy(tx->frame, p, n);
    }
    return 0;
}

static void tx_done(struct direct *d, struct pending *tx, int ack)
{
    union wpa_event_data e = {0};
    e.tx_status.type = (tx->frame[0] >> 2) & 3;
    e.tx_status.stype = tx->frame[0] >> 4;
    e.tx_status.dst = tx->frame + 4;
    e.tx_status.data = tx->frame;
    e.tx_status.data_len = tx->size;
    e.tx_status.ack = ack;
    e.tx_status.link_id = -1;
    wpa_supplicant_event(d->ctx, EVENT_TX_STATUS, &e);
    tx->cookie = 0;
}

static int send_mlme(void *priv, const u8 *p, size_t n, int noack, unsigned int freq,
                     const u16 *offs, size_t count, int clear, unsigned int wait, int link)
{
    struct direct *d = priv;
    if (n < 24 || (freq && freq != d->freq))
        return -1;
    return transmit(d, p, n, !noack && !(p[4] & 1));
}

static int send_action(void *priv, unsigned int freq, unsigned int wait,
                       const u8 *dst, const u8 *src, const u8 *bss,
                       const u8 *body, size_t n, int no_cck, int link)
{
    struct direct *d = priv;
    u8 frame[ARP2P_MAX];
    if (n > sizeof(frame) - 24 || (freq && freq != d->freq) ||
        os_memcmp(src, d->mac, 6))
        return -1;
    header(d, frame, 0xd0, dst, bss);
    os_memcpy(frame + 24, body, n);
    return transmit(d, frame, n + 24, 1);
}

static int report_probe(void *priv, int report)
{
    ((struct direct *)priv)->report = report;
    return 0;
}

static void roc_start(void *ctx, void *arg)
{
    struct direct *d = ctx;
    union wpa_event_data e = {0};
    e.remain_on_channel.freq = d->freq;
    e.remain_on_channel.duration = d->remain;
    eloop_register_timeout(d->remain / 1000, d->remain % 1000 * 1000, roc_end, d, NULL);
    wpa_supplicant_event(d->ctx, EVENT_REMAIN_ON_CHANNEL, &e);
}

static void roc_end(void *ctx, void *arg)
{
    struct direct *d = ctx;
    union wpa_event_data e = {0};
    d->roc = 0;
    e.remain_on_channel.freq = d->freq;
    e.remain_on_channel.duration = d->remain;
    wpa_supplicant_event(d->ctx, EVENT_CANCEL_REMAIN_ON_CHANNEL, &e);
}

static int remain(void *priv, unsigned int freq, unsigned int duration, const u8 *filter)
{
    struct direct *d = priv;
    if (d->roc || d->count || duration > 5000 ||
        (d->role == AR_DEVICE ? tune(d, AR_DEVICE, freq, NULL) : d->freq != freq))
        return -1;
    d->remain = duration;
    d->roc = 1;
    return eloop_register_timeout(0, 0, roc_start, d, NULL);
}

static int cancel_remain(void *priv)
{
    struct direct *d = priv;
    eloop_cancel_timeout(roc_start, d, NULL);
    eloop_cancel_timeout(roc_end, d, NULL);
    if (d->roc)
        return eloop_register_timeout(0, 0, roc_end, d, NULL);
    return 0;
}

static void scan_next(void *ctx, void *arg)
{
    struct direct *d = ctx;
    union wpa_event_data e = {0};
    if (d->next < d->count) {
        unsigned int f = d->channels[d->next++];
        if (!tune(d, AR_DEVICE, f, NULL) &&
            (!d->probe_len || !transmit(d, d->probe, d->probe_len, 0))) {
            eloop_register_timeout(0, 110000, scan_next, d, NULL);
            return;
        }
        e.scan_info.aborted = 1;
    }
    e.scan_info.freqs = (int *)d->channels;
    e.scan_info.num_freqs = d->count;
    d->count = 0;
    wpa_supplicant_event(d->ctx, EVENT_SCAN_RESULTS, &e);
}

static int scan(void *priv, struct wpa_driver_scan_params *s)
{
    struct direct *d = priv;
    unsigned int i;
    u8 *p = d->probe;
    if (d->count || d->roc || d->role == AR_OWNER || d->phase == LINK ||
        s->num_ssids > 1 || s->ssids[0].ssid_len > 32 ||
        s->extra_ies_len > sizeof(d->probe) - 58 - sizeof(rates))
        return -1;
    wpa_scan_results_free(d->results);
    d->results = os_zalloc(sizeof(*d->results));
    if (!d->results)
        return -1;
    d->next = 0;
    d->probe_len = 0;
    if (s->freqs) {
        for (i = 0; s->freqs[i] && d->count < 11; ++i)
            if (ar_freq(s->freqs[i]))
                d->channels[d->count++] = s->freqs[i];
    } else {
        for (i = 0; i < 11; ++i)
            d->channels[d->count++] = 2412 + 5 * i;
    }
    if (!d->count)
        return -1;
    if (s->num_ssids) {
        header(d, p, 0x40, broadcast, broadcast);
        p += 24;
        *p++ = 0;
        *p++ = s->ssids[0].ssid_len;
        if (s->ssids[0].ssid_len) {
            os_memcpy(p, s->ssids[0].ssid, s->ssids[0].ssid_len);
            p += s->ssids[0].ssid_len;
        }
        os_memcpy(p, rates, sizeof(rates));
        p += sizeof(rates);
        if (s->extra_ies_len) {
            os_memcpy(p, s->extra_ies, s->extra_ies_len);
            p += s->extra_ies_len;
        }
        d->probe_len = p - d->probe;
    }
    return eloop_register_timeout(0, 0, scan_next, d, NULL);
}

static void remember(struct direct *d, struct ar_message *m)
{
    struct wpa_scan_res *r, *old = NULL, **list;
    struct wpa_scan_results *s = d->results;
    const u8 *ies, *beacon = NULL;
    size_t i, n, beacon_len = 0;
    if (!s || !d->count || m->size < 36 || m->size > ARP2P_MAX)
        return;
    for (i = 0; i < s->num; ++i)
        if (!os_memcmp(s->res[i]->bssid, m->bytes + 16, 6) &&
            s->res[i]->freq == (int)m->freq)
            break;
    if (i == SCAN_LIMIT)
        return;
    if (i < s->num)
        old = s->res[i];
    /* A GO may suppress P2P elements in a response to an ordinary WPS
     * probe. Keep the beacon IEs too, irrespective of arrival order. */
    ies = m->bytes + 36;
    n = m->size - 36;
    if (m->bytes[0] == 0x80) {
        beacon = ies;
        beacon_len = n;
        if (old && d->have_probe[i]) {
            ies = (const u8 *)(old + 1);
            n = old->ie_len;
        }
    } else if (old) {
        beacon = (const u8 *)(old + 1) + old->ie_len;
        beacon_len = old->beacon_ie_len;
    }
    r = os_zalloc(sizeof(*r) + n + beacon_len);
    if (!r)
        return;
    if (i == s->num) {
        list = os_realloc_array(s->res, i + 1, sizeof(*list));
        if (!list) {
            os_free(r);
            return;
        }
        s->res = list;
        ++s->num;
    }
    s->res[i] = r;
    r->freq = m->freq;
    r->level = m->value;
    r->flags = WPA_SCAN_LEVEL_DBM;
    os_memcpy(r->bssid, m->bytes + 16, 6);
    r->tsf = WPA_GET_LE64(m->bytes + 24);
    r->beacon_int = WPA_GET_LE16(m->bytes + 32);
    r->caps = WPA_GET_LE16(m->bytes + 34);
    d->have_probe[i] = ies != beacon;
    r->ie_len = n;
    r->beacon_ie_len = beacon_len;
    os_memcpy(r + 1, ies, n);
    if (beacon_len)
        os_memcpy((u8 *)(r + 1) + n, beacon, beacon_len);
    os_free(old);
}

static struct wpa_scan_results *results(void *priv)
{
    struct direct *d = priv;
    struct wpa_scan_results *s = d->results;
    d->results = NULL;
    return s;
}

static void reject(struct direct *d, unsigned int code, int timeout)
{
    union wpa_event_data e = {0};
    eloop_cancel_timeout(join_send, d, NULL);
    d->phase = IDLE;
    e.assoc_reject.bssid = d->bssid;
    e.assoc_reject.status_code = code;
    e.assoc_reject.timed_out = timeout;
    wpa_supplicant_event(d->ctx, EVENT_ASSOC_REJECT, &e);
}

static void join_send(void *ctx, void *arg)
{
    struct direct *d = ctx;
    u8 auth[30];
    if (d->phase != AUTH && d->phase != ASSOC)
        return;
    if (++d->attempts > 3) {
        reject(d, 1, 1);
        return;
    }
    if (d->phase == AUTH) {
        header(d, auth, 0xb0, d->bssid, d->bssid);
        os_memcpy(auth + 24, "\0\0\1\0\0\0", 6);
        transmit(d, auth, sizeof(auth), 0);
    } else
        transmit(d, d->request, d->request_len, 0);
    eloop_register_timeout(0, ASSOC_TIMEOUT * 1000, join_send, d, NULL);
}

static int associate(void *priv, struct wpa_driver_associate_params *p)
{
    struct direct *d = priv;
    u8 *out = d->request;
    unsigned int freq = p->freq.freq ? p->freq.freq : p->freq_hint;
    if (!p->ssid || !p->ssid_len || p->ssid_len > 32 || d->count ||
        p->wpa_ie_len > sizeof(d->request) - 62 - sizeof(rates))
        return -1;
    os_memcpy(d->ssid, p->ssid, p->ssid_len);
    d->ssid_len = p->ssid_len;
    eloop_cancel_timeout(join_send, d, NULL);
    if (p->mode == IEEE80211_MODE_AP)
        return tune(d, AR_OWNER, freq, NULL);
    if (p->mode != IEEE80211_MODE_INFRA || !p->bssid ||
        tune(d, AR_CLIENT, freq, p->bssid))
        return -1;
    header(d, out, 0, d->bssid, d->bssid);
    out += 24;
    WPA_PUT_LE16(out, WLAN_CAPABILITY_ESS | WLAN_CAPABILITY_SHORT_SLOT_TIME |
                  WLAN_CAPABILITY_PRIVACY);
    WPA_PUT_LE16(out + 2, 1);
    out += 4;
    *out++ = 0;
    *out++ = p->ssid_len;
    os_memcpy(out, p->ssid, p->ssid_len);
    out += p->ssid_len;
    os_memcpy(out, rates, sizeof(rates));
    out += sizeof(rates);
    if (p->wpa_ie_len) {
        os_memcpy(out, p->wpa_ie, p->wpa_ie_len);
        out += p->wpa_ie_len;
    }
    d->request_len = out - d->request;
    d->phase = AUTH;
    d->attempts = 0;
    join_send(d, NULL);
    return 0;
}

static int leave(void *priv, const u8 *addr, u16 reason)
{
    struct direct *d = priv;
    u8 f[26];
    if (d->role != AR_CLIENT)
        return 0;
    eloop_cancel_timeout(join_send, d, NULL);
    if (d->phase == LINK) {
        header(d, f, 0xc0, d->bssid, d->bssid);
        WPA_PUT_LE16(f + 24, reason);
        transmit(d, f, sizeof(f), 0);
    }
    return tune(d, AR_DEVICE, d->freq, NULL);
}

static int set_key(void *priv, struct wpa_driver_set_key_params *p)
{
    struct direct *d = priv;
    struct ar_message m = { .op = AR_KEY, .id = p->key_idx };
    int ret;
    if (p->alg == WPA_ALG_NONE && (d->role == AR_DEVICE || m.id > 3))
        return 0;
    if (m.id > 3 || (p->alg != WPA_ALG_NONE &&
        (p->alg != WPA_ALG_CCMP || p->key_len != 16 || (!m.id && !p->addr) ||
         (p->seq_len && (p->seq_len != sizeof(m.sequence) || !p->seq)))))
        return -1;
    if (p->addr)
        os_memcpy(m.peer, p->addr, 6);
    if (p->alg != WPA_ALG_NONE) {
        m.size = 16;
        if (p->seq_len)
            os_memcpy(m.sequence, p->seq, sizeof(m.sequence));
        os_memcpy(m.bytes, p->key, 16);
    }
    ret = exchange(d, &m);
    forced_memzero(&m, sizeof(m));
    return ret;
}

static int get_seqnum(const char *name, void *priv, const u8 *addr, int idx,
                      int link_id, u8 *seq)
{
    struct ar_message m = { .op = AR_GET_SEQUENCE, .id = idx };
    if (m.id > 3 || exchange(priv, &m))
        return -1;
    os_memcpy(seq, m.sequence, sizeof(m.sequence));
    return 0;
}

static int port(struct direct *d, const u8 *peer, int open)
{
    struct ar_message m = { .op = AR_PORT, .value = !!open };
    os_memcpy(m.peer, peer, 6);
    if (exchange(d, &m))
        return -1;
    if (open)
        assign_address(d);
    else
        release_address(d);
    return 0;
}

static int supp_port(void *priv, int open)
{
    struct direct *d = priv;
    if (d->role != AR_CLIENT)
        return 0;
    return port(d, d->bssid, open);
}

static int set_ap(void *priv, struct wpa_driver_ap_params *p)
{
    struct direct *d = priv;
    struct ar_message m = { .op = AR_BEACON, .id = p->beacon_int };
    u8 tim[] = { WLAN_EID_TIM, 4, 0, 1, 0, 0 };
    if (d->role != AR_OWNER || !p->head || p->head_len < 36 ||
        p->head_len > ARP2P_MAX - sizeof(tim) ||
        p->tail_len > ARP2P_MAX - sizeof(tim) - p->head_len)
        return -1;
    os_memcpy(m.bytes, p->head, p->head_len);
    os_memcpy(m.bytes + p->head_len, tim, sizeof(tim));
    if (p->tail_len)
        os_memcpy(m.bytes + p->head_len + sizeof(tim), p->tail, p->tail_len);
    m.size = p->head_len + sizeof(tim) + p->tail_len;
    return exchange(d, &m);
}

static int stop_ap(void *priv, int link)
{
    struct direct *d = priv;
    return d->role == AR_OWNER ? tune(d, AR_DEVICE, d->freq, NULL) : 0;
}

static int deinit_ap(void *priv)
{
    return stop_ap(priv, -1);
}

static int sta_add(void *priv, struct hostapd_sta_add_params *p)
{
    struct direct *d = priv;
    if (!p->addr || !ar_peer(p->addr) || (ar_peer(d->peer) &&
        os_memcmp(p->addr, d->peer, 6)))
        return -1;
    if (ar_peer(d->peer))
        return 0;
    if (port(d, p->addr, 0))
        return -1;
    os_memcpy(d->peer, p->addr, 6);
    return 0;
}

static int sta_remove(void *priv, const u8 *addr)
{
    struct direct *d = priv;
    struct ar_message m = { .op = AR_KEY };
    if (!os_memcmp(addr, d->peer, 6)) {
        port(d, addr, 0);
        exchange(d, &m);
        os_memset(d->peer, 0, 6);
        port(d, d->peer, 0);
    }
    return 0;
}

static int sta_flags(void *priv, const u8 *addr, unsigned int total,
                     unsigned int add, unsigned int mask)
{
    struct direct *d = priv;
    if (os_memcmp(addr, d->peer, 6))
        return -1;
    if ((add & WPA_STA_AUTHORIZED) || !(mask & WPA_STA_AUTHORIZED))
        return port(d, addr, total & WPA_STA_AUTHORIZED);
    return 0;
}

static int sta_kick(struct direct *d, const u8 *addr, u16 reason, u8 type)
{
    u8 f[26];
    header(d, f, type, addr, d->mac);
    WPA_PUT_LE16(f + 24, reason);
    return transmit(d, f, sizeof(f), 0);
}

static int sta_deauth(void *priv, const u8 *own, const u8 *addr, u16 reason, int link)
{
    return sta_kick(priv, addr, reason, 0xc0);
}

static int sta_disassoc(void *priv, const u8 *own, const u8 *addr, u16 reason, int link)
{
    return sta_kick(priv, addr, reason, 0xa0);
}

static int eapol_tx(void *priv, const u8 *dest, u16 proto, const u8 *p,
                    size_t n, int no_encrypt, int link)
{
    struct direct *d = priv;
    struct ar_message m = { .op = AR_TRANSMIT, .freq = d->freq, .value = !no_encrypt };
    if (proto != 0x888e || n > sizeof(m.bytes) - 32 || d->role == AR_DEVICE)
        return -1;
    header(d, m.bytes, 8, dest, d->role == AR_OWNER ? d->mac : dest);
    m.bytes[1] = d->role == AR_OWNER ? 2 : 1;
    os_memcpy(m.bytes + 24, "\xaa\xaa\3\0\0\0\x88\x8e", 8);
    os_memcpy(m.bytes + 32, p, n);
    m.size = 32 + n;
    return exchange(d, &m);
}

static int ap_eapol(void *priv, const u8 *dst, const u8 *p, size_t n,
                    int encrypt, const u8 *mac, u32 flags, int link)
{
    return eapol_tx(priv, dst, 0x888e, p, n, !encrypt, link);
}

static void rx(struct direct *d, struct ar_message *m)
{
    union wpa_event_data e = {0};
    u8 *p = m->bytes;
    size_t n = m->size;
    if (n < 24 || m->freq != d->freq)
        return;
    if (p[0] == 8 && ar_eapol(p + 24, n - 24)) {
        e.eapol_rx.src = p + 10;
        e.eapol_rx.data = p + 32;
        e.eapol_rx.data_len = n - 32;
        e.eapol_rx.encrypted = m->id ? FRAME_ENCRYPTED : FRAME_NOT_ENCRYPTED;
        e.eapol_rx.link_id = -1;
        wpa_supplicant_event(d->ctx, EVENT_EAPOL_RX, &e);
        return;
    }
    if (!ar_mgmt(p, n))
        return;
    if (p[0] == 0x50 || p[0] == 0x80) {
        remember(d, m);
        return;
    }
    if (d->role == AR_CLIENT && !os_memcmp(p + 10, d->bssid, 6) &&
        !os_memcmp(p + 16, d->bssid, 6) && !os_memcmp(p + 4, d->mac, 6)) {
        if (d->phase == AUTH && p[0] == 0xb0 &&
            !WPA_GET_LE16(p + 24) && WPA_GET_LE16(p + 26) == 2) {
            if (WPA_GET_LE16(p + 28)) {
                reject(d, WPA_GET_LE16(p + 28), 0);
                return;
            }
            eloop_cancel_timeout(join_send, d, NULL);
            d->phase = ASSOC;
            d->attempts = 0;
            join_send(d, NULL);
            return;
        }
        if (d->phase == ASSOC && p[0] == 0x10) {
            if (WPA_GET_LE16(p + 26)) {
                reject(d, WPA_GET_LE16(p + 26), 0);
                return;
            }
            eloop_cancel_timeout(join_send, d, NULL);
            d->phase = LINK;
            e.assoc_info.req_ies = d->request + 28;
            e.assoc_info.req_ies_len = d->request_len - 28;
            e.assoc_info.resp_ies = p + 30;
            e.assoc_info.resp_ies_len = n - 30;
            e.assoc_info.freq = d->freq;
            wpa_supplicant_event(d->ctx, EVENT_ASSOC, &e);
            return;
        }
        if (p[0] == 0xa0 || p[0] == 0xc0) {
            eloop_cancel_timeout(join_send, d, NULL);
            e.deauth_info.addr = p + 10;
            e.deauth_info.reason_code = WPA_GET_LE16(p + 24);
            tune(d, AR_DEVICE, d->freq, NULL);
            wpa_supplicant_event(d->ctx, EVENT_DEAUTH, &e);
            return;
        }
    }
    if (p[0] == 0x40 && d->role == AR_DEVICE && d->report) {
        e.rx_probe_req.sa = p + 10;
        e.rx_probe_req.da = p + 4;
        e.rx_probe_req.bssid = p + 16;
        e.rx_probe_req.ie = p + 24;
        e.rx_probe_req.ie_len = n - 24;
        e.rx_probe_req.ssi_signal = m->value;
        wpa_supplicant_event(d->ctx, EVENT_RX_PROBE_REQ, &e);
    } else if (p[0] == 0xd0 || d->role == AR_OWNER) {
        e.rx_mgmt.frame = p;
        e.rx_mgmt.frame_len = n;
        e.rx_mgmt.freq = m->freq;
        e.rx_mgmt.ssi_signal = m->value;
        e.rx_mgmt.link_id = -1;
        e.rx_mgmt.drv_priv = d;
        wpa_supplicant_event(d->ctx, EVENT_RX_MGMT, &e);
    }
}

static void lease_request(struct direct *d, const struct ar_message *request)
{
    struct wpa_supplicant *s = d->ctx;
    struct ar_message m = { .op = AR_LEASE_REPLY, .size = AR_LEASE_SIZE };
    if (d->role == AR_OWNER && d->address_ready && ar_peer(d->peer) &&
        d->freq == request->freq && ar_lease_reply(request->bytes, request->size,
            d->mac, d->peer, s->conf->ip_addr_go, s->conf->ip_addr_start, m.bytes))
        exchange(d, &m);
}

static void poll_radio(void *ctx, void *arg)
{
    struct direct *d = ctx;
    unsigned int i, j;
    for (i = 0; i < ARP2P_QUEUE; i++) {
        struct ar_message m = { .op = AR_POLL };
        int ret = exchange(d, &m);
        if (ret < 0) {
            eloop_terminate();
            return;
        }
        if (!ret)
            break;
        if (m.op == AR_RX)
            rx(d, &m);
        else if (m.op == AR_LEASE_REQUEST)
            lease_request(d, &m);
        else if (m.op == AR_TX_RESULT && m.id)
            for (j = 0; j < TX_LIMIT; ++j)
                if (d->pending[j].cookie == m.id)
                    tx_done(d, &d->pending[j], m.value);
    }
    for (i = 0; i < TX_LIMIT; ++i)
        if (d->pending[i].cookie && GetTickCount() - d->pending[i].start >= 500)
            tx_done(d, &d->pending[i], 0);
    eloop_register_timeout(0, 5000, poll_radio, d, NULL);
}

const struct wpa_driver_ops wpa_driver_ar9485_ops = {
    .name = "ar9485",
    .desc = "ReactOS AR9485 Wi-Fi Direct",
    .init = direct_init,
    .deinit = direct_deinit,
    .get_capa = get_capa,
    .get_mac_addr = get_mac,
    .get_hw_feature_data = get_modes,
    .get_bssid = get_bssid,
    .get_ssid = get_ssid,
    .scan2 = scan,
    .get_scan_results2 = results,
    .remain_on_channel = remain,
    .cancel_remain_on_channel = cancel_remain,
    .probe_req_report = report_probe,
    .send_action = send_action,
    .send_mlme = send_mlme,
    .associate = associate,
    .deauthenticate = leave,
    .set_key = set_key,
    .get_seqnum = get_seqnum,
    .set_supp_port = supp_port,
    .set_ap = set_ap,
    .deinit_ap = deinit_ap,
    .stop_ap = stop_ap,
    .sta_add = sta_add,
    .sta_remove = sta_remove,
    .sta_set_flags = sta_flags,
    .sta_deauth = sta_deauth,
    .sta_disassoc = sta_disassoc,
    .tx_control_port = eapol_tx,
    .hapd_send_eapol = ap_eapol,
};
