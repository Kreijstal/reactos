/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host test of the rtw88 hardware layer against the chip model
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Every file the driver links from rtw88/ runs here, through the same
 * rtw88_hw.h calls the miniport makes, against rtw88_sim, once for each
 * chip (RTL8821CU, RTL8814AU): probe (efuse decode, chip version, firmware
 * load into DMEM/IMEM), start (power-on, MAC/BB/RF tables, firmware
 * general info; on the 8821CU also the startup failures the driver must
 * survive), channel setup on both bands and every RF path, the 8814A's
 * own IQK on join,
 * a scan that hears the model AP's beacons through the receive-descriptor
 * parser, an Open System join through the transmit-descriptor builder,
 * the security CAM layout for pairwise and group keys, the data-frame
 * descriptor, aggregated receive with a firmware C2H transmit report in
 * the middle, and power-off.
 *
 * Build and run: tool/host/build-and-run.sh
 * By hand:       rtw88test [-v] [-chip 8821c|8814a] FIRMWARE
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtw88_sim.h"
#include "rtw88_hw.h"

/* Bit positions the test reads back, spelled out from the hardware docs
 * as the vendored headers record them (tx.h, sec.h, reg.h). */
#define TXD_QSEL(w1)        (((w1) >> 8) & 0x1f)
#define TXD_MACID(w1)       ((w1) & 0xff)
#define TXD_RATE_ID(w1)     (((w1) >> 16) & 0x1f)
#define TXD_SEC(w1)         (((w1) >> 22) & 0x3)
#define TXD_USE_RATE(w3)    (((w3) >> 8) & 1)
#define TXD_DISFB(w3)       (((w3) >> 10) & 1)
#define TXD_RATE(w4)        ((w4) & 0x7f)
#define TXD_SPE_RPT(w2)     (((w2) >> 19) & 1)
#define TXD_SW_SEQ(w9)      (((w9) >> 12) & 0xfff)
#define TXD_SW_DEFINE(w6)   ((w6) & 0xfff)
#define QSEL_TID0           0
#define QSEL_MGMT           18
#define REG_TXPAUSE_ADDR    0x0522

static rtw88_sim Sim;
static unsigned int Chip = RTW88_CHIP_8821C;
static unsigned int TxDesc;     /* Rtw88HwTxDescSize() */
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
/*  Host backend of rtw_compat.h                                       */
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

uint64_t rtw_compat_now_us(void)
{
    return Sim.now_us;
}

unsigned long rtw_compat_jiffies(void)
{
    return (unsigned long)(Sim.now_us / 1000);
}

void rtw_compat_udelay(uint32_t us)
{
    sim_advance(&Sim, us);
}

void rtw_compat_msleep(uint32_t ms)
{
    sim_advance(&Sim, (uint64_t)ms * 1000);
}

/* ------------------------------------------------------------------ */
/*  The bus, onto the model; every transfer also costs 100 us, as a     */
/*  USB 2 control transfer roughly does.                                */
/* ------------------------------------------------------------------ */

static int BusRead(void *Ctx, unsigned int Address, void *Buffer, unsigned int Length)
{
    sim_advance(&Sim, 100);
    return sim_reg_read(&Sim, Address, Buffer, Length);
}

static int BusWrite(void *Ctx, unsigned int Address, const void *Buffer, unsigned int Length)
{
    sim_advance(&Sim, 100);
    return sim_reg_write(&Sim, Address, Buffer, Length);
}

static int BusBulkOut(void *Ctx, unsigned int Pipe, const void *Buffer, unsigned int Length)
{
    sim_advance(&Sim, 200);
    return sim_bulk_out(&Sim, Pipe, Buffer, Length);
}

static int Pending[2], Outstanding, MaxOutstanding, FailBegin, FailCompletion;
static unsigned int RfAtDrain;

static void *BusBegin(void *Ctx, unsigned int Pipe, const void *Buffer, unsigned int Length)
{
    int slot = Outstanding;

    if (slot >= 2 || Pipe != 0 || Length != 80)
    {
        CHECK(0, "invalid startup transfer");
        return NULL;
    }
    if (FailBegin == slot + 1 || BusBulkOut(Ctx, Pipe, Buffer, Length))
        return NULL;
    Pending[slot] = 1;
    if (++Outstanding > MaxOutstanding)
        MaxOutstanding = Outstanding;
    return &Pending[slot];
}

static int BusFinish(void *Token)
{
    int *entry = Token;
    CHECK(*entry == 1, "duplicate completion");
    *entry = 0;
    --Outstanding;
    RfAtDrain = Sim.info_at_rf_enable;
    return FailCompletion == (entry - Pending) + 1 ? -1 : 0;
}

static const RTW88_BUS Bus = { NULL, BusRead, BusWrite, BusBulkOut, BusBegin, BusFinish };

/* ------------------------------------------------------------------ */
/*  Receive capture                                                    */
/* ------------------------------------------------------------------ */

typedef struct
{
    unsigned int Frames;
    unsigned int Beacons;
    unsigned int ProbeResponses;
    unsigned int AuthResponses;
    unsigned int AssocResponses;
    char Ssid[33];
    unsigned int Frequency;
    int Rssi;
    unsigned char LastFrame[512];
    unsigned int LastLength;
} RX_CAPTURE;

static void OnFrame(void *Context, unsigned char *Frame, unsigned int Length,
                    const RTW88_RX_INFO *Info)
{
    RX_CAPTURE *Cap = Context;
    unsigned char Subtype = Frame[0] & 0xfc;

    Cap->Frames++;
    Cap->Frequency = Info->Frequency;
    Cap->Rssi = Info->Rssi;
    Cap->LastLength = Length < sizeof(Cap->LastFrame) ? Length : sizeof(Cap->LastFrame);
    memcpy(Cap->LastFrame, Frame, Cap->LastLength);

    if (Subtype == 0x80 || Subtype == 0x50)
    {
        /* SSID IE right after the fixed fields */
        if (Length > 38 && Frame[36] == 0 && Frame[37] < 33)
        {
            memcpy(Cap->Ssid, Frame + 38, Frame[37]);
            Cap->Ssid[Frame[37]] = 0;
        }
        if (Subtype == 0x80)
            Cap->Beacons++;
        else
            Cap->ProbeResponses++;
    }
    else if (Subtype == 0xb0)
        Cap->AuthResponses++;
    else if (Subtype == 0x10)
        Cap->AssocResponses++;
}

static unsigned char RxBuf[32768];

static unsigned int Drain(RTW88_HW *Hw, RX_CAPTURE *Cap)
{
    unsigned int n, total = 0;

    while ((n = sim_bulk_in(&Sim, RxBuf, sizeof(RxBuf))) != 0)
        total += Rtw88HwReceive(Hw, RxBuf, n, OnFrame, Cap);
    return total;
}

static unsigned int TxReports, TxReportAcked;
static unsigned char TxReportSn;

static void OnTxReport(void *Context, unsigned char Sn, int Acked)
{
    TxReports++;
    TxReportSn = Sn;
    TxReportAcked += Acked ? 1 : 0;
}

/* ------------------------------------------------------------------ */

static unsigned short Seq;

static unsigned int BuildMgmt(unsigned char *f, unsigned char subtype,
                              const unsigned char *da, const unsigned char *sa,
                              const unsigned char *bssid)
{
    memset(f, 0, 24);
    f[0] = subtype;
    memcpy(f + 4, da, 6);
    memcpy(f + 10, sa, 6);
    memcpy(f + 16, bssid, 6);
    f[22] = (unsigned char)(Seq << 4);
    f[23] = (unsigned char)(Seq >> 4);
    Seq++;
    return 24;
}

static int Send(RTW88_HW *Hw, const unsigned char *Frame, unsigned int Length,
                unsigned int Kind, unsigned int Security, int Report,
                unsigned char *Sn)
{
    unsigned char Buf[2048];
    int Pipe;

    Pipe = Rtw88HwFillTxDesc(Hw, Buf, Frame, Length, Kind, Security, Report, Sn);
    if (Pipe < 0)
        return Pipe;
    memcpy(Buf + TxDesc, Frame, Length);
    return sim_bulk_out(&Sim, (unsigned int)Pipe, Buf, TxDesc + Length) ? -1 : Pipe;
}

static unsigned char *LoadFile(const char *Path, size_t *Length)
{
    FILE *f = fopen(Path, "rb");
    unsigned char *Data;
    long n;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    Data = malloc(n);
    if (fread(Data, 1, n, f) != (size_t)n)
    {
        fclose(f);
        free(Data);
        return NULL;
    }
    fclose(f);
    *Length = (size_t)n;
    return Data;
}

/* ------------------------------------------------------------------ */
/*  Tests                                                              */
/* ------------------------------------------------------------------ */

static const unsigned char Mac[6] = {0x00, 0xe0, 0x4c, 0x88, 0x11, 0xc8};
static const unsigned char ApMac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

static void TestEfuseEncoder(void)
{
    unsigned char Log[512], Phys[512];
    int n;

    memset(Log, 0xff, sizeof(Log));
    Log[0] = 0x29;
    Log[0x107] = 0xaa;
    Log[0x1f8] = 0x55;              /* block 63: two-byte header */
    n = sim_efuse_encode(Log, sizeof(Log), Phys, sizeof(Phys));
    CHECK(n == 3 + 4 + 4, "encoded %d bytes", n);
    CHECK(Phys[0] == 0x0e && Phys[1] == 0x29 && Phys[2] == 0xff,
          "block 0 header %02x %02x %02x", Phys[0], Phys[1], Phys[2]);
    /* block 32 (0x100/8), word 3 (0x106/2 - 0x100/2) -> 2-byte header */
    CHECK(Phys[3] == ((32 & 7) << 5 | 0x0f) && Phys[4] == ((32 >> 3) << 4 | 0x7),
          "block 32 header %02x %02x", Phys[3], Phys[4]);
}

/* The 8821CU's startup H2C path (glue.c's queued general/PHYDM info and
 * its FIFO check, main.c's MAC wake): every failure the driver must back
 * out of, then a start that succeeds despite transient ones. */
static void TestStart8821C(RTW88_HW *Hw)
{
    Sim.fw_ok = 0;
    Sim.mac_asleep = Sim.ignore_wake = 1;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted an inaccessible MAC");
    CHECK(Sim.wake_requests == 1, "expected one bounded wake attempt");
    Sim.ignore_wake = 0;
    Sim.fail_h2c = 100;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "startup accepted a lost H2C");
    CHECK(!Sim.mac_asleep && Sim.wake_requests == 2, "MAC did not wake");
    CHECK(!Sim.h2c_pkts, "sent follow-up after general info failed");
    CHECK(Rtw88HwFailedStartupPipe(Hw) == 0, "wrong startup pipe");
    CHECK(!Sim.fw_running || Sim.reg[0x0100] == 0xea, "MAC still active after H2C failure");
    Sim.fw_ok = 0;
    FailBegin = 2;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted a partial submission");
    CHECK(!Outstanding && MaxOutstanding == 1, "first transfer leaked");
    FailBegin = 0;
    Sim.queue_busy = 100;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted queue with only one slot free");
    CHECK(!Outstanding && Sim.busy_reads == 100, "queue polling not bounded");
    Sim.hide_fifo = 100;
    Sim.fifo_reads = Sim.window_restored = 0;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted USB success with missing FIFO header");
    CHECK(!Outstanding && Sim.fifo_reads == 100 && Sim.window_restored,
          "failed FIFO check leaked requests or window state");
    Sim.fifo_header_xor = 0x02;
    Sim.fifo_reads = Sim.window_restored = 0;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted wrong H2C category");
    CHECK(!Outstanding && Sim.fifo_reads == 100 && Sim.window_restored,
          "bad header left FIFO window selected");
    Sim.fifo_header_xor = 0;
    FailCompletion = 1;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted failed first completion");
    CHECK(!Outstanding && MaxOutstanding == 2, "second transfer leaked");
    CHECK(Rtw88HwFailedStartupPipe(Hw) == 0, "completion failure lost pipe");
    FailCompletion = 2;
    CHECK(Rtw88HwStart(Hw, Mac) != 0, "accepted failed second completion");
    CHECK(!Outstanding, "queue not drained on second failure");
    FailCompletion = 0;
    RfAtDrain = Sim.info_at_rf_enable = MaxOutstanding = 0;
    Sim.fail_h2c = 2;
    Sim.hide_fifo = 3;
    Sim.fifo_header_xor = 0x80; /* acknowledgement flag */
    Sim.queue_busy = 2;
    Sim.busy_reads = Sim.fifo_reads = Sim.window_restored = 0;
    CHECK(Rtw88HwStart(Hw, Mac) == 0, "start");
    CHECK(Sim.busy_reads == 2 && Sim.fifo_reads == 4 && Sim.window_restored,
          "transient queue or FIFO delay not handled");
    CHECK(!Outstanding && MaxOutstanding == 2 && RfAtDrain == 2,
          "startup did not overlap both commands with RF setup");
    CHECK(Sim.info_at_rf_enable == 2, "firmware setup missing before RF enable");
}

int main(int argc, char **argv)
{
    const char *FwPath = NULL;
    unsigned char *Fw;
    size_t FwLen;
    RTW88_HW *Hw;
    RTW88_HW_INFO Info;
    RX_CAPTURE Cap;
    unsigned char Frame[256], Sn = 0;
    unsigned int n, i;
    int Pipe, Cam;

    setvbuf(stdout, NULL, _IONBF, 0);

    for (i = 1; i < (unsigned int)argc; i++)
    {
        if (!strcmp(argv[i], "-v"))
            Verbose = 1;
        else if (!strcmp(argv[i], "-chip") && i + 1 < (unsigned int)argc)
        {
            i++;
            if (!strcmp(argv[i], "8814a"))
                Chip = RTW88_CHIP_8814A;
            else if (strcmp(argv[i], "8821c"))
            {
                printf("unknown chip %s\n", argv[i]);
                return 2;
            }
        }
        else
            FwPath = argv[i];
    }
    if (!FwPath)
        FwPath = Chip == RTW88_CHIP_8814A ? "rtw8814a_fw.bin" : "rtw8821c_fw.bin";
    printf("chip %s, firmware %s\n", Chip == RTW88_CHIP_8814A ? "RTL8814AU" : "RTL8821CU",
           FwPath);

    Fw = LoadFile(FwPath, &FwLen);
    if (!Fw)
    {
        printf("cannot read firmware %s\n", FwPath);
        return 2;
    }

    TestEfuseEncoder();

    /* ---- probe ---------------------------------------------------- */
    sim_init(&Sim, Chip, Mac, Chip == RTW88_CHIP_8814A ? 0x01 : 0x00, 1);
    Sim.verbose = Verbose;
    Sim.expect_fw = Fw;
    Sim.expect_fw_len = FwLen;
    sim_ap_init(&Sim, 6, ApMac, "ReactOS-rtw88");

    Hw = Rtw88HwCreate(&Bus, Chip, 3, RTW88_USB_SPEED_HIGH, Fw, (unsigned int)FwLen);
    CHECK(Hw != NULL, "create");
    if (!Hw)
        return 1;
    TxDesc = Rtw88HwTxDescSize(Hw);
    CHECK(TxDesc == (Chip == RTW88_CHIP_8814A ? 40u : 48u) && TxDesc == Sim.tx_desc_size,
          "descriptor size %u", TxDesc);
    Rtw88HwSetTxReportCallback(Hw, OnTxReport, NULL);

    CHECK(Rtw88HwProbe(Hw, &Info) == 0, "probe failed");
    CHECK(!memcmp(Info.MacAddress, Mac, 6) && Info.MacValid,
          "efuse MAC %02x:%02x:%02x:%02x:%02x:%02x",
          Info.MacAddress[0], Info.MacAddress[1], Info.MacAddress[2],
          Info.MacAddress[3], Info.MacAddress[4], Info.MacAddress[5]);
    CHECK(Info.CutVersion == 1, "cut %u", Info.CutVersion);
    if (Chip == RTW88_CHIP_8814A)
    {
        /* Four RF paths; at high speed rtw8814a_read_rf_type() settles
         * on 2T2R (efuse 0xff = 4T4R), so two streams, 80 MHz, VHT. */
        CHECK(Info.RfPathNum == 4, "rf paths %u", Info.RfPathNum);
        CHECK(Info.HwCapNss == 2, "nss %u", Info.HwCapNss);
        CHECK(Info.HwCapBw == 0x7, "bw cap %x", Info.HwCapBw);
        CHECK(Info.RfeOption == 1, "rfe %u", Info.RfeOption);
        CHECK(Info.FwVersion == 33 && Info.FwSubVersion == 6 && Info.FwH2cVersion == 6,
              "firmware %u.%u h2c %u", Info.FwVersion, Info.FwSubVersion,
              Info.FwH2cVersion);
    }
    else
    {
        CHECK(Info.RfPathNum == 1, "rf paths %u", Info.RfPathNum);
        CHECK(Info.RfeOption == 0, "rfe %u", Info.RfeOption);
    }
    CHECK(Info.ChannelPlan == 0x20, "channel plan %02x", Info.ChannelPlan);
    CHECK(Info.CrystalCap == 0x20, "crystal %02x", Info.CrystalCap);
    CHECK(!Info.BtCoex, "btcoex %u", Info.BtCoex);
    CHECK(Info.FwVersion != 0, "firmware version %u.%u.%u", Info.FwVersion,
          Info.FwSubVersion, Info.FwSubIndex);
    /* probe powers up, loads the firmware once, powers down */
    CHECK(Sim.fw_ok, "firmware image check during probe");
    CHECK(Sim.ddma_ops > 0 && Sim.rsvd_pages > 0, "ddma %u rsvd %u",
          Sim.ddma_ops, Sim.rsvd_pages);
    CHECK(Sim.reg[0x0100] == 0xea || !Sim.fw_running,
          "chip still on after probe: CR %02x", Sim.reg[0x0100]);
    printf("probe: fw %u.%u.%u h2c %u, %lu reg reads, %lu writes, %u DDMA, %u pages\n",
           Info.FwVersion, Info.FwSubVersion, Info.FwSubIndex, Info.FwH2cVersion,
           Sim.reg_reads, Sim.reg_writes, Sim.ddma_ops, Sim.rsvd_pages);

    /* ---- start ---------------------------------------------------- */
    if (Chip == RTW88_CHIP_8821C)
        TestStart8821C(Hw);
    else
        CHECK(Rtw88HwStart(Hw, Mac) == 0, "start");
    CHECK(Rtw88HwFailedStartupPipe(Hw) == -1, "stale startup failure");
    CHECK(Sim.fw_running && Sim.fw_ok, "firmware running %d ok %d",
          Sim.fw_running, Sim.fw_ok);
    CHECK(Sim.reg[0x0100] != 0xea, "MAC still off");
    CHECK(!memcmp(Sim.reg + 0x0610, Mac, 6), "port 0 MAC");
    CHECK(Sim.h2c_box_writes + Sim.h2c_pkts > 0, "no H2C after start");
    CHECK(Sim.tx_bad_desc == 0, "%u bad descriptors", Sim.tx_bad_desc);
    for (i = 0; i < Sim.rf_paths; i++)
        CHECK(sim_rf_path_channel(&Sim, i) == 1, "start channel path %u: %u", i,
              sim_rf_path_channel(&Sim, i));
    CHECK(Rtw88HwRegisterErrors(Hw) == 0, "register errors");

    /* ---- channels ------------------------------------------------- */
    Rtw88HwSetChannel(Hw, 11);
    CHECK(sim_rf_channel(&Sim) == 11, "ch 11 -> RF %u", sim_rf_channel(&Sim));
    Rtw88HwSetChannel(Hw, 36);
    CHECK(sim_rf_channel(&Sim) == 36, "ch 36 -> RF %u", sim_rf_channel(&Sim));
    /* RF 0x18 bits 17:16 select the band (01 = 5 GHz on this chip) */
    CHECK((Sim.rf[0][0x18] >> 16 & 3) == 1, "5 GHz band bits, RF18 %05x", Sim.rf[0][0x18]);
    Rtw88HwSetChannel(Hw, 149);
    CHECK(sim_rf_channel(&Sim) == 149, "ch 149 -> RF %u", sim_rf_channel(&Sim));
    for (i = 1; i < Sim.rf_paths; i++)
        CHECK(sim_rf_path_channel(&Sim, i) == 149 && (Sim.rf[i][0x18] >> 16 & 3) == 1,
              "ch 149 path %u -> RF18 %05x", i, Sim.rf[i][0x18]);
    Rtw88HwSetChannel(Hw, 1);
    CHECK((Sim.rf[0][0x18] >> 16 & 3) == 0, "2.4 GHz band bits, RF18 %05x", Sim.rf[0][0x18]);
    CHECK(Rtw88HwChannelToFrequency(6) == 2437 && Rtw88HwChannelToFrequency(36) == 5180,
          "channel->frequency");

    /* ---- scan: beacons through the RX descriptor parser ------------ */
    memset(&Cap, 0, sizeof(Cap));
    Rtw88HwScanStart(Hw);
    for (i = 1; i <= 13; i++)
    {
        Rtw88HwSetChannel(Hw, i);
        Sim.rxq_len = 0;            /* what was in flight is lost on retune */
        sim_advance(&Sim, 120000);
        Drain(Hw, &Cap);
    }
    Rtw88HwScanComplete(Hw);
    CHECK(Cap.Beacons >= 1, "beacons heard %u", Cap.Beacons);
    CHECK(!strcmp(Cap.Ssid, "ReactOS-rtw88"), "ssid '%s'", Cap.Ssid);
    CHECK(Cap.Rssi == -42, "rssi %d", Cap.Rssi);

    /* ---- a 5 GHz AP: OFDM beacons, the other half of the PHY status -- */
    sim_ap_init(&Sim, 36, ApMac, "ReactOS-rtw88-5G");
    memset(&Cap, 0, sizeof(Cap));
    Rtw88HwScanStart(Hw);
    Rtw88HwSetChannel(Hw, 36);
    Sim.rxq_len = 0;
    sim_advance(&Sim, 220000);
    Drain(Hw, &Cap);
    Rtw88HwScanComplete(Hw);
    CHECK(Cap.Beacons >= 2 && !strcmp(Cap.Ssid, "ReactOS-rtw88-5G"),
          "5 GHz beacons %u ssid '%s'", Cap.Beacons, Cap.Ssid);
    CHECK(Cap.Frequency == 5180 && Cap.Rssi == -42, "5 GHz frequency %u rssi %d",
          Cap.Frequency, Cap.Rssi);
    sim_ap_init(&Sim, 6, ApMac, "ReactOS-rtw88");

    /* probe request from the descriptor builder, answered by the AP */
    Rtw88HwSetChannel(Hw, 6);
    Sim.rxq_len = 0;
    memset(&Cap, 0, sizeof(Cap));
    {
        static const unsigned char Bcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        n = BuildMgmt(Frame, 0x40, Bcast, Mac, Bcast);
        Frame[n++] = 0;
        Frame[n++] = 0;             /* wildcard SSID */
        Pipe = Send(Hw, Frame, n, RTW88_TX_MGMT, RTW88_SEC_NONE, 0, NULL);
        CHECK(Pipe >= 0, "probe request pipe %d", Pipe);
        CHECK(TXD_QSEL(Sim.last_tx_desc[1]) == QSEL_MGMT, "mgmt qsel %u",
              TXD_QSEL(Sim.last_tx_desc[1]));
        CHECK(TXD_USE_RATE(Sim.last_tx_desc[3]) && TXD_DISFB(Sim.last_tx_desc[3]) &&
              TXD_RATE(Sim.last_tx_desc[4]) == 0 /* DESC_RATE1M */,
              "mgmt rate w3 %08x w4 %08x", Sim.last_tx_desc[3], Sim.last_tx_desc[4]);
        CHECK(TXD_SW_SEQ(Sim.last_tx_desc[9]) == (unsigned)(Seq - 1),
              "sw seq %u", TXD_SW_SEQ(Sim.last_tx_desc[9]));
        Drain(Hw, &Cap);
        CHECK(Cap.ProbeResponses == 1, "probe responses %u", Cap.ProbeResponses);
    }

    /* ---- join ----------------------------------------------------- */
    Rtw88HwSetBssid(Hw, ApMac);
    CHECK(!memcmp(Sim.reg + 0x0618, ApMac, 6), "BSSID register");
    {
        uint64_t T0 = Sim.now_us;

        Rtw88HwPrepareJoin(Hw);
        CHECK(Sim.now_us - T0 < 1000000, "join preparation took %llu us",
              (unsigned long long)(Sim.now_us - T0));
        if (Chip == RTW88_CHIP_8814A)
        {
            /* rtw8814a_iqk(): LO leakage, TX and RX IQ on each of the four
             * paths, every shot completing first time. */
            CHECK(Sim.iqk_shots == 12, "IQK one-shots %u", Sim.iqk_shots);
            CHECK(Sim.reg[REG_TXPAUSE_ADDR] == 0, "TX still paused after IQK: %02x",
                  Sim.reg[REG_TXPAUSE_ADDR]);
        }
        else
        {
            /* The IQK handshake: the firmware's 0xabcde in RF 0x08 ends
             * the poll at once, and the driver clears it again. */
            CHECK(Sim.rf[0][0x08] == 0, "RF 0x08 left at %05x", Sim.rf[0][0x08]);
        }
    }

    n = BuildMgmt(Frame, 0xb0, ApMac, Mac, ApMac);
    memset(Frame + n, 0, 6);
    Frame[n + 2] = 1;               /* transaction 1 */
    n += 6;
    CHECK(Send(Hw, Frame, n, RTW88_TX_MGMT, RTW88_SEC_NONE, 0, NULL) >= 0, "auth send");
    Drain(Hw, &Cap);
    CHECK(Cap.AuthResponses == 1, "auth responses %u", Cap.AuthResponses);

    n = BuildMgmt(Frame, 0x00, ApMac, Mac, ApMac);
    Frame[n++] = 0x01; Frame[n++] = 0x00;       /* capability */
    Frame[n++] = 10; Frame[n++] = 0;            /* listen interval */
    Frame[n++] = 0; Frame[n++] = 13;
    memcpy(Frame + n, "ReactOS-rtw88", 13); n += 13;
    Frame[n++] = 1; Frame[n++] = 4;
    Frame[n++] = 0x82; Frame[n++] = 0x84; Frame[n++] = 0x8b; Frame[n++] = 0x96;
    CHECK(Send(Hw, Frame, n, RTW88_TX_MGMT, RTW88_SEC_NONE, 0, NULL) >= 0, "assoc send");
    Drain(Hw, &Cap);
    CHECK(Cap.AssocResponses == 1 && Sim.ap.associated, "assoc responses %u",
          Cap.AssocResponses);

    {
        static const unsigned char Rates[] = {0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24};
        unsigned int Before = Sim.h2c_box_writes;

        Rtw88HwAssociated(Hw, 1, Rates, sizeof(Rates));
        CHECK(Sim.h2c_box_writes > Before, "no H2C for media status / RA info");
        CHECK((Sim.reg[0x06a8] | (Sim.reg[0x06a9] << 8)) == 1, "AID register");
    }

    /* ---- keys: the security CAM ------------------------------------ */
    {
        unsigned char Tk[16], Gtk[16];

        for (i = 0; i < 16; i++)
        {
            Tk[i] = (unsigned char)(0x10 + i);
            Gtk[i] = (unsigned char)(0x80 + i);
        }
        Cam = Rtw88HwSetKey(Hw, 1, 0, RTW88_CIPHER_CCMP, Tk, 16, ApMac);
        CHECK(Cam == 4, "pairwise CAM slot %d", Cam);
        if (Cam >= 0)
        {
            uint32_t w0 = Sim.cam[Cam][0];
            CHECK((w0 & 3) == 0 && ((w0 >> 2) & 7) == 4 && !(w0 & (1 << 6)) &&
                  (w0 & (1 << 15)) && ((w0 >> 16) & 0xff) == ApMac[0] &&
                  (w0 >> 24) == ApMac[1], "pairwise CAM w0 %08x", w0);
            CHECK(Sim.cam[Cam][1] == (uint32_t)(ApMac[2] | ApMac[3] << 8 |
                                                ApMac[4] << 16 | (uint32_t)ApMac[5] << 24),
                  "pairwise CAM w1 %08x", Sim.cam[Cam][1]);
            CHECK(Sim.cam[Cam][2] == 0x13121110 && Sim.cam[Cam][5] == 0x1f1e1d1c,
                  "pairwise key words %08x %08x", Sim.cam[Cam][2], Sim.cam[Cam][5]);
        }
        Cam = Rtw88HwSetKey(Hw, 0, 1, RTW88_CIPHER_TKIP, Gtk, 16, NULL);
        CHECK(Cam == 1, "group CAM slot %d", Cam);
        if (Cam >= 0)
        {
            uint32_t w0 = Sim.cam[Cam][0];
            CHECK((w0 & 3) == 1 && ((w0 >> 2) & 7) == 2 && (w0 & (1 << 6)) &&
                  ((w0 >> 16) & 0xff) == 0xff, "group CAM w0 %08x", w0);
        }
        Rtw88HwClearKey(Hw, 1);
        CHECK(Sim.cam[1][0] == 0, "cleared CAM w0 %08x", Sim.cam[1][0]);
    }

    /* ---- data descriptor ------------------------------------------ */
    n = BuildMgmt(Frame, 0x08, ApMac, Mac, ApMac);
    Frame[1] = 0x41;                /* ToDS | Protected */
    memset(Frame + n, 0xab, 8 + 64);
    n += 8 + 64;
    Pipe = Send(Hw, Frame, n, RTW88_TX_DATA, RTW88_SEC_CCMP, 1, &Sn);
    CHECK(Pipe >= 0, "data pipe %d", Pipe);
    CHECK(TXD_QSEL(Sim.last_tx_desc[1]) == QSEL_TID0, "data qsel %u",
          TXD_QSEL(Sim.last_tx_desc[1]));
    CHECK(TXD_SEC(Sim.last_tx_desc[1]) == 3, "data sec type %u", TXD_SEC(Sim.last_tx_desc[1]));
    CHECK(!TXD_USE_RATE(Sim.last_tx_desc[3]), "data must use firmware RA, w3 %08x",
          Sim.last_tx_desc[3]);
    CHECK(TXD_RATE_ID(Sim.last_tx_desc[1]) != 0, "data rate id %u",
          TXD_RATE_ID(Sim.last_tx_desc[1]));
    CHECK(TXD_SPE_RPT(Sim.last_tx_desc[2]) && TXD_SW_DEFINE(Sim.last_tx_desc[6]) == Sn &&
          (Sn & 3) == 0 && Sn != 0, "report bit / sn %02x w6 %08x", Sn, Sim.last_tx_desc[6]);

    /* pipe mapping for each endpoint count */
    for (i = 1; i <= 4; i++)
    {
        RTW88_HW *H2 = Rtw88HwCreate(&Bus, Chip, i, RTW88_USB_SPEED_HIGH, Fw,
                                     (unsigned int)FwLen);
        unsigned char D[64];
        int P;

        CHECK(H2 != NULL, "create with %u pipes", i);
        if (!H2)
            continue;
        n = BuildMgmt(Frame, 0x40, ApMac, Mac, ApMac);
        P = Rtw88HwFillTxDesc(H2, D, Frame, n, RTW88_TX_MGMT, 0, 0, NULL);
        CHECK(P >= 0 && P < (int)i, "%u pipes: mgmt on pipe %d", i, P);
        P = Rtw88HwFillTxDesc(H2, D, Frame, n, RTW88_TX_DATA, 0, 0, NULL);
        CHECK(P >= 0 && P < (int)i, "%u pipes: data on pipe %d", i, P);
        Rtw88HwDestroy(H2);
    }

    /* ---- aggregated receive with a C2H transmit report ------------- */
    {
        unsigned char Agg[1024];
        unsigned int Off = 0;
        RX_CAPTURE Cap2;
        uint32_t w0;

        memset(Agg, 0, sizeof(Agg));
        memset(&Cap2, 0, sizeof(Cap2));

        /* frame 1: a data frame, no PHY status */
        n = BuildMgmt(Frame, 0x08, Mac, ApMac, ApMac);
        Frame[1] = 0x02;
        memset(Frame + n, 0x5a, 40);
        n += 40;
        w0 = (n + 4) | (0u << 16);
        memcpy(Agg + Off, &w0, 4);
        memcpy(Agg + Off + 24, Frame, n);
        Off += (24 + n + 4 + 7) & ~7u;

        /* a C2H: CCX transmit report for Sn, status 0 (acked) */
        w0 = 2 + 8;
        memcpy(Agg + Off, &w0, 4);
        Agg[Off + 8 + 3] = 0x10;    /* w2 bit 28: C2H */
        Agg[Off + 24 + 0] = 0x03;   /* C2H_CCX_TX_RPT */
        Agg[Off + 24 + 1] = 0x00;
        Agg[Off + 24 + 2 + 0] = 0x00;
        Agg[Off + 24 + 2 + 6] = Sn;
        Off += (24 + 10 + 7) & ~7u;

        /* frame 2 */
        w0 = (n + 4);
        memcpy(Agg + Off, &w0, 4);
        memcpy(Agg + Off + 24, Frame, n);
        Off += 24 + n + 4;

        n = Rtw88HwReceive(Hw, Agg, Off, OnFrame, &Cap2);
        CHECK(n == 2 && Cap2.Frames == 2, "aggregate frames %u", n);
        CHECK(Cap2.LastLength == 24 + 40 + 4, "frame length (with FCS) %u", Cap2.LastLength);
        CHECK(Cap2.Rssi == -100, "no-PHY-status RSSI %d", Cap2.Rssi);
        Rtw88HwService(Hw);
        CHECK(TxReports == 1 && TxReportAcked == 1 && TxReportSn == Sn,
              "tx report %u acked %u sn %02x", TxReports, TxReportAcked, TxReportSn);
    }

    /* ---- data both ways: an ARP request the model's network answers,
     *      as a QoS data frame, through the receive walker ------------- */
    {
        RX_CAPTURE Cap4;
        static const unsigned char Arp[28] = {
            0, 1, 8, 0, 6, 4, 0, 1,
            0x00, 0xe0, 0x4c, 0x88, 0x11, 0xc8, 192, 168, 88, 100,
            0, 0, 0, 0, 0, 0, 192, 168, 88, 1 };

        memset(&Cap4, 0, sizeof(Cap4));
        Drain(Hw, &Cap4);
        memset(&Cap4, 0, sizeof(Cap4));
        n = BuildMgmt(Frame, 0x08, ApMac, Mac, ApMac);
        Frame[1] = 0x01;                            /* ToDS */
        memcpy(Frame + n, "\xaa\xaa\x03\x00\x00\x00\x08\x06", 8);
        memcpy(Frame + n + 8, Arp, sizeof(Arp));
        n += 8 + sizeof(Arp);
        CHECK(Send(Hw, Frame, n, RTW88_TX_DATA, RTW88_SEC_NONE, 0, NULL) >= 0, "arp send");
        CHECK(Sim.ap.arp_replies == 1, "model ARP replies %u", Sim.ap.arp_replies);
        Drain(Hw, &Cap4);
        CHECK(Cap4.Frames == 1 && Cap4.LastFrame[0] == 0x88 &&
              Cap4.LastLength == 26 + 8 + 28 + 4 &&
              Cap4.LastFrame[26 + 6] == 0x08 && Cap4.LastFrame[26 + 7] == 0x06,
              "ARP reply: %u frames, fc %02x len %u", Cap4.Frames, Cap4.LastFrame[0],
              Cap4.LastLength);
    }

    /* ---- a reported frame through the model: C2H CCX report ---------- */
    {
        unsigned int Before, ModelBefore;
        RX_CAPTURE Cap3;

        memset(&Cap3, 0, sizeof(Cap3));
        /* The earlier data frame's report is still queued: take it first. */
        Drain(Hw, &Cap3);
        Rtw88HwService(Hw);
        Before = TxReports;
        ModelBefore = Sim.tx_reports;
        n = BuildMgmt(Frame, 0x48, ApMac, Mac, ApMac);     /* null data */
        Frame[1] = 0x01;
        CHECK(Send(Hw, Frame, n, RTW88_TX_DATA_LOWRATE, RTW88_SEC_NONE, 1, &Sn) >= 0,
              "null data send");
        CHECK(Sim.tx_reports == ModelBefore + 1, "model sent %u reports",
              Sim.tx_reports - ModelBefore);
        Drain(Hw, &Cap3);
        Rtw88HwService(Hw);
        CHECK(TxReports == Before + 1 && TxReportSn == Sn && TxReportAcked == TxReports,
              "null data report %u sn %02x/%02x acked %u", TxReports, TxReportSn, Sn,
              TxReportAcked);
    }

    /* ---- watchdog -------------------------------------------------- */
    sim_advance(&Sim, 2500000);
    Rtw88HwService(Hw);
    CHECK(Rtw88HwRegisterErrors(Hw) == 0, "register errors after watchdog");

    /* ---- leave ----------------------------------------------------- */
    Rtw88HwDisassociated(Hw);
    CHECK((Sim.reg[0x06a8] | (Sim.reg[0x06a9] << 8)) == 0, "AID cleared");
    Rtw88HwStop(Hw);
    CHECK(Sim.reg[0x0100] == 0xea || !Sim.fw_running, "powered off");
    CHECK(Sim.tx_bad_desc == 0, "%u bad descriptors", Sim.tx_bad_desc);
    Rtw88HwDestroy(Hw);

    /* ---- the 8814AU at SuperSpeed: three streams -------------------- */
    if (Chip == RTW88_CHIP_8814A)
    {
        RTW88_HW *H3 = Rtw88HwCreate(&Bus, Chip, 3, RTW88_USB_SPEED_SUPER, Fw,
                                     (unsigned int)FwLen);

        CHECK(H3 != NULL, "create at SuperSpeed");
        if (H3)
        {
            CHECK(Rtw88HwProbe(H3, &Info) == 0, "probe at SuperSpeed");
            CHECK(Info.RfPathNum == 4 && Info.HwCapNss == 3, "SuperSpeed: paths %u nss %u",
                  Info.RfPathNum, Info.HwCapNss);
            Rtw88HwDestroy(H3);
        }
    }
    free(Fw);

    printf("%d checks, %d failures\n", Checks, Failures);
    return Failures ? 1 : 0;
}
