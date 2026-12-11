/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host test of the rtlwifi hardware layer against the chip model
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Every file the driver links from rtlwifi/ runs here, through the same
 * rtl8723be_hw.h calls the miniport makes, against rtl8723be_sim: probe
 * (PCI configuration, chip version, efuse decode, BT coexistence settings,
 * the firmware request), start (power-on, firmware download into the
 * 8051's RAM and its start, MAC/BB/RF tables, interrupts), channel setup,
 * a scan that hears the model AP through the receive-descriptor parser, an
 * Open System join through the transmit-descriptor builder, the reserved
 * page and media status the firmware is told about on association, the
 * security CAM layout for pairwise and group keys, the data descriptor
 * (CCMP, firmware rate adaptation), a firmware C2H transmit report for a
 * null-data frame, the interrupt status path, and power-off.
 *
 * Build and run: tool/host/build-and-run.sh [rtl8723befw_36.bin] [-v]
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtl8723be_sim.h"
#include "rtl8723be_hw.h"

#define MMIO_BASE   ((uintptr_t)0x7f0000000000ull)

static rtl8723be_sim Sim;
static int Verbose;
static int Failures;
static int Checks;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        Checks++;                                                           \
        if (!(cond)) {                                                      \
            Failures++;                                                     \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);          \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

/* ------------------------------------------------------------------ */
/*  Host backend of rtw_compat.h / rtl_compat.h                         */
/* ------------------------------------------------------------------ */

int RtwDbgPrint(const char *Format, ...)
{
    va_list Args;

    if (!Verbose)
        return 0;
    va_start(Args, Format);
    vprintf(Format, Args);
    va_end(Args);
    return 0;
}

uint64_t rtw_compat_now_us(void) { return Sim.now_us; }
unsigned long rtw_compat_jiffies(void) { return (unsigned long)(Sim.now_us / 1000); }
void rtw_compat_udelay(uint32_t us) { sim_advance(&Sim, us); }
void rtw_compat_msleep(uint32_t ms) { sim_advance(&Sim, (uint64_t)ms * 1000); }

/* MMIO: every access costs a microsecond of model time, so polling loops
 * that never sleep still see time pass. */
static uint32_t mmio_off(const volatile void *a)
{
    uintptr_t p = (uintptr_t)a;

    if (p < MMIO_BASE || p >= MMIO_BASE + SIM_REG_SIZE)
    {
        printf("FATAL: MMIO access outside BAR: %p\n", (void *)a);
        abort();
    }
    sim_advance(&Sim, 1);
    return (uint32_t)(p - MMIO_BASE);
}
uint8_t readb(const volatile void *a) { return (uint8_t)sim_read(&Sim, mmio_off(a), 1); }
uint16_t readw(const volatile void *a) { return (uint16_t)sim_read(&Sim, mmio_off(a), 2); }
uint32_t readl(const volatile void *a) { return sim_read(&Sim, mmio_off(a), 4); }
void writeb(uint8_t v, volatile void *a) { sim_write(&Sim, mmio_off(a), v, 1); }
void writew(uint16_t v, volatile void *a) { sim_write(&Sim, mmio_off(a), v, 2); }
void writel(uint32_t v, volatile void *a) { sim_write(&Sim, mmio_off(a), v, 4); }

/* ------------------------------------------------------------------ */
/*  The bus                                                             */
/* ------------------------------------------------------------------ */

static uint8_t Config[4096];
static unsigned int DmaLive;

static void *BusAlloc(void *Ctx, unsigned int Size, unsigned long long *Phys)
{
    uint32_t pa;
    void *va = sim_alloc_dma(&Sim, Size, &pa);

    if (va)
        DmaLive++;
    *Phys = pa;
    return va;
}

static void BusFree(void *Ctx, unsigned int Size, void *Va, unsigned long long Phys)
{
    unsigned int i;

    for (i = 0; i < Sim.dma_count; i++)
        if (Sim.dma[i].va == Va)
        {
            free(Va);
            Sim.dma[i].va = NULL;
            DmaLive--;
            return;
        }
    CHECK(0, "free of unknown DMA block %p", Va);
}

static int BusReadConfig(void *Ctx, unsigned int Off, void *Buf, unsigned int Len)
{
    if (Off + Len > sizeof(Config))
        return -1;
    memcpy(Buf, Config + Off, Len);
    return 0;
}

static int BusWriteConfig(void *Ctx, unsigned int Off, const void *Buf, unsigned int Len)
{
    if (Off + Len > sizeof(Config))
        return -1;
    memcpy(Config + Off, Buf, Len);
    return 0;
}

static void InitConfig(void)
{
    memset(Config, 0, sizeof(Config));
    Config[0x00] = 0xec; Config[0x01] = 0x10;
    Config[0x02] = 0x23; Config[0x03] = 0xb7;
    Config[0x04] = 0x02;                    /* memory space only */
    Config[0x34] = 0x40;
    Config[0x40] = 0x01; Config[0x41] = 0x50;   /* PM */
    Config[0x50] = 0x05; Config[0x51] = 0x70;   /* MSI */
    Config[0x70] = 0x10; Config[0x71] = 0x00;   /* PCIe */
    Config[0x80] = 0x42;                        /* LNKCTL: L1 */
}

/* ------------------------------------------------------------------ */
/*  Callbacks                                                           */
/* ------------------------------------------------------------------ */

static unsigned int RxFrames, RxBeacons, RxProbeResp, RxAuth, RxAssoc, RxData;
static unsigned int RxDecrypted;
static char RxSsid[33];
static unsigned int TxDone;
static unsigned int Reports, LastReportSn = 0xffff, LastReportAcked;

static void OnRx(void *Ctx, unsigned char *Frame, unsigned int Length,
                 const RTL8723BE_RX_INFO *Info)
{
    RxFrames++;
    CHECK(Info->Frequency == 2407 + 5 * Sim.ap_channel, "rx frequency %u",
          Info->Frequency);
    if (Frame[1] & 0x40)
        RxDecrypted += Info->Decrypted;
    switch (Frame[0])
    {
    case 0x80:
        RxBeacons++;
        break;
    case 0x50:
        RxProbeResp++;
        if (Length > 24 + 12 + 2 && Frame[36] == 0)
        {
            memcpy(RxSsid, Frame + 38, Frame[37] < 32 ? Frame[37] : 32);
            RxSsid[Frame[37] < 32 ? Frame[37] : 32] = 0;
        }
        break;
    case 0xb0:
        RxAuth++;
        break;
    case 0x10:
        RxAssoc++;
        break;
    case 0x08:
        RxData++;
        break;
    }
    CHECK(Length >= 24 + 4, "short frame %u", Length);
    CHECK(!memcmp(Frame + Length - 4, "\x5a\x5a\x5a\x5a", 4), "FCS kept");
}

static void OnTxDone(void *Ctx, void *Cookie)
{
    TxDone++;
}

static void OnReport(void *Ctx, unsigned short Sn, int Acked)
{
    Reports++;
    LastReportSn = Sn;
    LastReportAcked = Acked;
}

static unsigned char *Slurp(const char *Path, unsigned int *Length)
{
    FILE *f = fopen(Path, "rb");
    unsigned char *b;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(n);
    if (fread(b, 1, n, f) != (size_t)n)
    {
        free(b);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *Length = (unsigned int)n;
    return b;
}

static const unsigned char Mac[6] = { 0x00, 0xe0, 0x4c, 0x23, 0xb7, 0x01 };
static const unsigned char Ap[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };

static unsigned int BuildHdr(unsigned char *f, unsigned char fc0,
                             unsigned char fc1, const unsigned char *a1,
                             const unsigned char *a3)
{
    memset(f, 0, 24);
    f[0] = fc0;
    f[1] = fc1;
    memcpy(f + 4, a1, 6);
    memcpy(f + 10, Mac, 6);
    memcpy(f + 16, a3, 6);
    return 24;
}

static const sim_tx_frame *LastTx(void)
{
    return Sim.tx_count ? &Sim.tx[(Sim.tx_count - 1) % SIM_MAX_TX_LOG] : NULL;
}

static void Pump(RTL8723BE_HW *Hw)
{
    Rtl8723HwReceive(Hw, OnRx, NULL);
    Rtl8723HwService(Hw);
}

int main(int argc, char **argv)
{
    static const unsigned char Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    static const unsigned char Rates[] = { 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const unsigned char Tk[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    RTL8723BE_BUS Bus;
    RTL8723BE_PCI_ID Id = { 0x10ec, 0xb723, 0x103c, 0x2231, 0 };
    RTL8723BE_PARAMS Params = { 0, 0, 0 };
    RTL8723BE_HW_INFO Info;
    RTL8723BE_HW *Hw;
    unsigned char *Fw, *AltFw;
    unsigned int FwLen = 0, AltFwLen = 0, Total, IsrRx, IsrTx, i, Before;
    unsigned short Sn;
    unsigned char f[512];
    unsigned int n;
    int Handle, GroupHandle;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2)
    {
        printf("usage: %s rtl8723befw_36.bin [rtl8723befw.bin] [-v]\n", argv[0]);
        return 2;
    }
    for (i = 2; i < (unsigned int)argc; i++)
        if (!strcmp(argv[i], "-v"))
        {
            Verbose = 1;
            Params.DebugLevel = 3;
            Params.DebugMask = ~0ull;
        }
    Fw = Slurp(argv[1], &FwLen);
    AltFw = (argc > 2 && strcmp(argv[2], "-v")) ? Slurp(argv[2], &AltFwLen) : NULL;
    if (!Fw)
    {
        printf("cannot read %s\n", argv[1]);
        return 2;
    }

    sim_init(&Sim, Mac);
    memcpy(Sim.ap_bssid, Ap, 6);
    Sim.ap_channel = 6;
    Sim.ap_ssid = "rtltest";
    InitConfig();

    memset(&Bus, 0, sizeof(Bus));
    Bus.Mmio = (volatile void *)MMIO_BASE;
    Bus.MmioLength = SIM_REG_SIZE;
    Bus.AllocCommon = BusAlloc;
    Bus.FreeCommon = BusFree;
    Bus.ReadConfig = BusReadConfig;
    Bus.WriteConfig = BusWriteConfig;

    /* ---- probe ---------------------------------------------------- */
    Hw = Rtl8723HwCreate(&Bus, &Id, &Params, Fw, FwLen, AltFw, AltFwLen);
    CHECK(Hw != NULL, "create");
    if (!Hw)
        return 1;
    CHECK(Rtl8723HwCreate(&Bus, &Id, &Params, Fw, FwLen, NULL, 0) == NULL,
          "a second adapter is refused");
    Rtl8723HwSetCallbacks(Hw, OnTxDone, OnReport, NULL);
    CHECK(Rtl8723HwProbe(Hw, &Info) == 0, "probe");
    CHECK(Config[0x04] == 0x07, "PCI command %#x (bus master)", Config[0x04]);
    CHECK(Config[0x70f] == 0x17, "config 0x70f");
    CHECK(Config[0x70 + 0x28] & 0x10, "completion timeout disabled");
    CHECK(Info.MacValid && !memcmp(Info.MacAddress, Mac, 6),
          "MAC %02x:%02x:%02x:%02x:%02x:%02x", Info.MacAddress[0],
          Info.MacAddress[1], Info.MacAddress[2], Info.MacAddress[3],
          Info.MacAddress[4], Info.MacAddress[5]);
    CHECK(Info.AutoloadOk, "autoload");
    CHECK(Info.EepromVid == 0x10ec && Info.EepromDid == 0xb723, "ids %04x:%04x",
          Info.EepromVid, Info.EepromDid);
    CHECK(Info.EepromSvid == 0x103c && Info.EepromSmid == 0x2231,
          "subsystem %04x:%04x", Info.EepromSvid, Info.EepromSmid);
    CHECK(Info.CutVersion == 1, "cut %u", Info.CutVersion);
    CHECK(Info.CrystalCap == 0x20, "crystal %#x", Info.CrystalCap);
    CHECK(Info.BtCoexist == 1, "btcoexist %u", Info.BtCoexist);
    CHECK(Info.BtAntNum == 1, "bt antennas %u", Info.BtAntNum);
    CHECK(Info.FirmwareName && !strcmp(Info.FirmwareName, "rtlwifi/rtl8723befw_36.bin"),
          "firmware %s", Info.FirmwareName ? Info.FirmwareName : "(none)");
    CHECK(Info.FirmwareSize == FwLen, "firmware size %u", Info.FirmwareSize);
    CHECK(Info.FwVersion == 36, "firmware version %u", Info.FwVersion);
    CHECK(Rtl8723HwRadioSwitch(Hw) == 1, "radio switch %d", Rtl8723HwRadioSwitch(Hw));

    /* ---- start ---------------------------------------------------- */
    CHECK(Rtl8723HwStart(Hw, Mac) == 0, "start");
    CHECK(Sim.fw_running, "8051 started");
    CHECK(!memcmp(Sim.fwmem, Fw + 32, FwLen - 32), "firmware RAM holds the image");
    CHECK(Sim.reg[0x100] != 0xea, "MAC powered (CR %#x)", Sim.reg[0x100]);
    CHECK(!memcmp(Sim.reg + 0x610, Mac, 6), "REG_MACID");
    CHECK(Sim.h2c_count > 0, "H2C commands after start");
    CHECK(sim_rf_channel(&Sim) == 1, "channel %u", sim_rf_channel(&Sim));
    CHECK(Sim.reg[0xb0] != 0 || Sim.reg[0xb1] != 0, "HIMR armed");
    CHECK(Sim.bad_dma == 0, "%u bad DMA accesses", Sim.bad_dma);

    /* ---- scan ----------------------------------------------------- */
    Rtl8723HwScanStart(Hw);
    for (i = 1; i <= 11; i++)
    {
        Rtl8723HwSetChannel(Hw, i);
        CHECK(sim_rf_channel(&Sim) == i, "channel %u -> RF %u", i, sim_rf_channel(&Sim));
        n = BuildHdr(f, 0x40, 0, Bcast, Bcast);
        f[n++] = 0; f[n++] = 0;
        f[n++] = 1; f[n++] = sizeof(Rates);
        memcpy(f + n, Rates, sizeof(Rates)); n += sizeof(Rates);
        CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_MGMT, RTL8723BE_SEC_NONE,
                                f, NULL) == 0, "probe request");
        CHECK(LastTx() && LastTx()->qsel == 0x12 && LastTx()->use_rate &&
              LastTx()->rate == 0 && LastTx()->queue == 6,
              "probe request descriptor qsel %#x rate %u use %u queue %u",
              LastTx()->qsel, LastTx()->rate, LastTx()->use_rate, LastTx()->queue);
        sim_beacon(&Sim);
        Pump(Hw);
    }
    Rtl8723HwScanComplete(Hw);
    CHECK(RxProbeResp == 1, "probe responses %u", RxProbeResp);
    CHECK(RxBeacons == 1, "beacons %u", RxBeacons);
    CHECK(!strcmp(RxSsid, "rtltest"), "ssid '%s'", RxSsid);
    CHECK(TxDone == 11, "tx done %u", TxDone);
    CHECK(Sim.rx_dropped == 0, "rx dropped %u", Sim.rx_dropped);
    Rtl8723HwInterruptCounts(Hw, &Total, &IsrRx, &IsrTx);
    CHECK(Rtl8723HwIsr(Hw) == 1, "ISR claims the pending ROK/MGNTDOK");
    CHECK(Rtl8723HwIsr(Hw) == 0, "ISR after acknowledge (HISR %08x HISRE %08x)",
          sim_read(&Sim, 0xb4, 4), sim_read(&Sim, 0xbc, 4));

    /* ---- join ----------------------------------------------------- */
    Rtl8723HwSetChannel(Hw, 6);
    Rtl8723HwSetBssid(Hw, Ap);
    CHECK(!memcmp(Sim.reg + 0x618, Ap, 6), "REG_BSSID");
    Rtl8723HwPrepareJoin(Hw);
    n = BuildHdr(f, 0xb0, 0, Ap, Ap);
    f[n++] = 0; f[n++] = 0; f[n++] = 1; f[n++] = 0; f[n++] = 0; f[n++] = 0;
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_MGMT, RTL8723BE_SEC_NONE, f, NULL) == 0,
          "auth");
    Pump(Hw);
    CHECK(Sim.ap_auth_seen == 1 && RxAuth == 1, "auth exchange %d/%u",
          Sim.ap_auth_seen, RxAuth);
    n = BuildHdr(f, 0x00, 0, Ap, Ap);
    f[n++] = 0x01; f[n++] = 0x04; f[n++] = 10; f[n++] = 0;
    f[n++] = 0; f[n++] = 7; memcpy(f + n, "rtltest", 7); n += 7;
    f[n++] = 1; f[n++] = sizeof(Rates); memcpy(f + n, Rates, sizeof(Rates)); n += sizeof(Rates);
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_MGMT, RTL8723BE_SEC_NONE, f, NULL) == 0,
          "assoc");
    Pump(Hw);
    CHECK(Sim.ap_assoc_seen == 1 && RxAssoc == 1, "assoc exchange %d/%u",
          Sim.ap_assoc_seen, RxAssoc);

    Before = Sim.h2c_count;
    Rtl8723HwAssociated(Hw, Ap, 1, 0x0401, Rates, sizeof(Rates));
    CHECK(Sim.h2c_count > Before, "media status / rate table H2C");
    CHECK(Sim.rsvd_pages >= 1, "reserved page downloaded (%u)", Sim.rsvd_pages);
    CHECK(Sim.bad_dma == 0, "%u bad DMA accesses", Sim.bad_dma);

    /* EAPOL message 2, before the PTK: lowest rate, with a report */
    n = BuildHdr(f, 0x08, 0x01, Ap, Ap);
    memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00\x88\x8e", 8); n += 8;
    memset(f + n, 0x01, 20); n += 20;
    Before = Reports;
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_DATA_LOWRATE, RTL8723BE_SEC_NONE,
                            f, &Sn) == 0, "eapol");
    Pump(Hw);
    CHECK(Reports == Before + 1, "EAPOL report");

    CHECK(LastTx()->use_rate && LastTx()->rate == 0 && LastTx()->spe_rpt,
          "EAPOL descriptor rate %u use %u report %u", LastTx()->rate,
          LastTx()->use_rate, LastTx()->spe_rpt);

    /* DHCP DISCOVER to the AP's network, which offers an address */
    {
        unsigned char *ip, *b;

        n = BuildHdr(f, 0x08, 0x01, Ap, Bcast);
        memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8); n += 8;
        ip = f + n;
        memset(ip, 0, 28 + 244);
        ip[0] = 0x45; ip[9] = 17;
        ip[20 + 1] = 68; ip[20 + 3] = 67;
        b = ip + 28;
        b[0] = 1; b[1] = 1; b[2] = 6;
        memcpy(b + 28, Mac, 6);
        memcpy(b + 236, "\x63\x82\x53\x63", 4);
        b[240] = 53; b[241] = 1; b[242] = 1; b[243] = 0xff;
        n += 28 + 244;
        Before = RxData;
        CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_DATA, RTL8723BE_SEC_NONE,
                                f, &Sn) == 0, "dhcp discover");
        CHECK(LastTx()->use_rate && LastTx()->rate == 0,
              "DHCP at the lowest rate (rtl_is_special_data)");
        Pump(Hw);
        CHECK(Sim.dhcp_offers == 1 && RxData == Before + 1, "DHCP offer %u, rx data %u",
              Sim.dhcp_offers, RxData - Before);
    }

    /* ---- keys ----------------------------------------------------- */
    Handle = Rtl8723HwSetKey(Hw, 1, 0, RTL8723BE_CIPHER_CCMP, Tk, 16, Ap);
    CHECK(Handle == 4, "pairwise handle %d", Handle);
    /* CAM entry: word 0 = valid | type AES (4 << 2) | key id, MAC in 0/1 */
    CHECK((Sim.cam[4][0] & 0x8000) && ((Sim.cam[4][0] >> 2) & 7) == 4,
          "pairwise CAM word 0 %08x", Sim.cam[4][0]);
    CHECK((Sim.cam[4][0] >> 16) == (Ap[0] | Ap[1] << 8) &&
          Sim.cam[4][1] == (uint32_t)(Ap[2] | Ap[3] << 8 | Ap[4] << 16 | Ap[5] << 24),
          "pairwise CAM address %08x %08x", Sim.cam[4][0], Sim.cam[4][1]);
    CHECK(Sim.cam[4][2] == 0x04030201, "pairwise CAM key %08x", Sim.cam[4][2]);
    GroupHandle = Rtl8723HwSetKey(Hw, 0, 1, RTL8723BE_CIPHER_CCMP, Tk, 16, NULL);
    CHECK(GroupHandle == 1, "group handle %d", GroupHandle);
    CHECK((Sim.cam[1][0] & 0x8000) && (Sim.cam[1][0] & 3) == 1 &&
          (Sim.cam[1][0] >> 16) == 0xffff, "group CAM word 0 %08x", Sim.cam[1][0]);

    /* ---- data ----------------------------------------------------- */
    n = BuildHdr(f, 0x08, 0x41, Ap, Bcast);     /* to DS, protected */
    memset(f + n, 0, 8); f[n + 3] = 0x20; n += 8;   /* CCMP header */
    memcpy(f + n, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8); n += 8;
    memset(f + n, 0x45, 40); n += 40;
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_DATA, RTL8723BE_SEC_CCMP, f, &Sn) == 0,
          "data");
    CHECK(LastTx() && LastTx()->sec == 3 && LastTx()->qsel == 0 &&
          !LastTx()->use_rate && LastTx()->queue == 1 && LastTx()->macid == 0,
          "data descriptor sec %u qsel %u use_rate %u queue %u macid %u",
          LastTx()->sec, LastTx()->qsel, LastTx()->use_rate, LastTx()->queue,
          LastTx()->macid);
    CHECK(Sn == 0xffff, "no report for ordinary data");

    /* null data (the link monitor's probe) gets a firmware report */
    n = BuildHdr(f, 0x48, 0x01, Ap, Ap);
    Before = Reports;
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_DATA_LOWRATE, RTL8723BE_SEC_NONE,
                            f, &Sn) == 0, "null data");
    CHECK(Sn != 0xffff && LastTx()->spe_rpt && LastTx()->sw_define == Sn,
          "report sn %#x, descriptor spe_rpt %u sw_define %#x", Sn,
          LastTx()->spe_rpt, LastTx()->sw_define);
    CHECK(LastTx()->use_rate && LastTx()->rate == 0, "null data at 1 Mbit/s");
    Pump(Hw);
    CHECK(Reports == Before + 1 && LastReportSn == Sn && LastReportAcked,
          "TX report %u sn %#x acked %u", Reports, LastReportSn, LastReportAcked);

    /* an encrypted frame the MAC decrypted */
    n = BuildHdr(f, 0x08, 0x42, Mac, Ap);
    memcpy(f + 4, Mac, 6); memcpy(f + 10, Ap, 6);
    memset(f + n, 0, 8); f[n + 3] = 0x20; n += 8;
    memset(f + n, 0x33, 40); n += 40;
    sim_rx(&Sim, f, n, 0, 1);
    Pump(Hw);
    CHECK(RxDecrypted == 1, "decrypted flag %u", RxDecrypted);

    /* the watchdog, a few times */
    for (i = 0; i < 4; i++)
    {
        sim_advance(&Sim, 2100000);
        Pump(Hw);
    }
    CHECK(TxDone == Sim.tx_count, "tx done %u of %u", TxDone, Sim.tx_count);
    CHECK(Rtl8723HwTxPending(Hw) == 0, "pending %u", Rtl8723HwTxPending(Hw));

    /* ---- teardown ------------------------------------------------- */
    Rtl8723HwClearKey(Hw, Handle);
    CHECK(!(Sim.cam[4][0] & 0x8000), "pairwise CAM entry cleared");
    Rtl8723HwClearKey(Hw, GroupHandle);
    Rtl8723HwDisassociated(Hw);
    Rtl8723HwSetBssid(Hw, NULL);
    Rtl8723HwStop(Hw);
    CHECK(Rtl8723HwIsr(Hw) == 0, "no interrupts after stop");
    CHECK(Rtl8723HwTransmit(Hw, f, n, RTL8723BE_TX_DATA, RTL8723BE_SEC_NONE, f, NULL) == -1,
          "transmit after stop");
    CHECK(Sim.bad_dma == 0, "%u bad DMA accesses", Sim.bad_dma);
    Rtl8723HwDestroy(Hw);
    CHECK(DmaLive == 0, "%u DMA blocks leaked", DmaLive);

    printf("%d checks, %d failures\n", Checks, Failures);
    free(Fw);
    free(AltFw);
    return Failures ? 1 : 0;
}
