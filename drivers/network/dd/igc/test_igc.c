/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Runs the hardware layer on a real device, on a Linux host
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The device must be bound to vfio-pci. No cable is needed: the PHY sends the
 * frames back. The device is reset at the end.
 *
 *   gcc -O2 -Wall -DIGC_HOST_TEST -o test_igc test_igc.c igc_hw.c
 *   ./test_igc 0000:57:00.0 [xx:xx:xx:xx:xx:xx [msi]]
 *
 * The second argument is the address it should have. The third one tests the way
 * interrupts are handled without MSI-X.
 */

#include "igc.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <linux/pci_regs.h>
#include <linux/vfio.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#define RING        256
#define BUFFERS     (2 * RING)
#define DMA_BASE    0x123400000ULL      /* Above 4 GB, to test the high halves */
#define DMA_LENGTH  (0x4000 + BUFFERS * IGC_BUFFER_SIZE)

static IGC_HW Hw;
static int Checks, Failures, Event;
static UCHAR *Memory;
static volatile IGC_DESCRIPTOR *TxRing, *RxRing;
static ULONG TxHead, RxNext;

#define check(Condition, ...) \
    do { Checks++; if (!(Condition)) { Failures++; printf("line %d: ", __LINE__); \
         printf(__VA_ARGS__); printf("\n"); } } while (0)
#define require(Condition, What) \
    do { if (!(Condition)) { perror(What); exit(2); } } while (0)

static double Now(void)
{
    struct timespec Time;
    clock_gettime(CLOCK_MONOTONIC, &Time);
    return Time.tv_sec + Time.tv_nsec / 1e9;
}

VOID IgcStall(ULONG Microseconds)
{
    double End = Now() + Microseconds / 1e6;
    while (Now() < End);
}

VOID IgcSleep(ULONG Milliseconds)
{
    usleep(Milliseconds * 1000);
}

static UCHAR *TxBuffer(ULONG i) { return Memory + 0x4000 + i * IGC_BUFFER_SIZE; }
static UCHAR *RxBuffer(ULONG i) { return TxBuffer(RING + i); }
static ULONG64 Bus(const UCHAR *p) { return DMA_BASE + (p - Memory); }

static VOID Arm(ULONG i)
{
    RxRing[i].CommandLength = 0;
    RxRing[i].Status = 0;
    RxRing[i].Address = Bus(RxBuffer(i));
}

static VOID Start(void)
{
    ULONG i;

    memset(Memory, 0, 0x4000);
    TxHead = RxNext = 0;
    for (i = 0; i < RING; i++)
        Arm(i);
    __sync_synchronize();
    IgcHwStart(&Hw);
}

static VOID Send(ULONG Length)
{
    TxRing[TxHead].Address = Bus(TxBuffer(TxHead));
    TxRing[TxHead].CommandLength = IGC_TXD_COMMAND | Length;
    TxRing[TxHead].Status = Length << IGC_TXD_PAYLOAD_SHIFT;
    TxHead = (TxHead + 1) % RING;
    __sync_synchronize();
    IgcWrite(&Hw, IGC_TDT(0), TxHead);
}

static VOID Fill(UCHAR *Data, const UCHAR *To, ULONG Length, ULONG Seed)
{
    ULONG i;

    memcpy(Data, To, 6);
    memcpy(Data + 6, Hw.MacAddress, 6);
    Data[12] = 0x88;    /* For experiments */
    Data[13] = 0xB5;
    for (i = 14; i < Length; i++)
        Data[i] = (UCHAR)((Seed * 7919 + i * 31) >> 2);
}

/* Returns the length of the next received frame, or 0 */
static ULONG Receive(const UCHAR **Data, int Milliseconds)
{
    double End = Now() + Milliseconds / 1e3;
    ULONG Length;

    while (!(RxRing[RxNext].CommandLength & IGC_RXD_STATUS_DONE))
        if (Now() > End)
            return 0;
    __sync_synchronize();
    check(!(RxRing[RxNext].CommandLength & IGC_RXD_ERROR_RXE), "received with an error");
    Length = RxRing[RxNext].Status & 0xFFFF;
    *Data = RxBuffer(RxNext);
    return Length;
}

static VOID Next(void)
{
    Arm(RxNext);
    __sync_synchronize();
    IgcWrite(&Hw, IGC_RDT(0), RxNext);
    RxNext = (RxNext + 1) % RING;
}

static BOOLEAN Interrupted(int Milliseconds)
{
    struct pollfd Poll = { Event, POLLIN, 0 };
    uint64_t Count;

    return poll(&Poll, 1, Milliseconds) == 1 && read(Event, &Count, sizeof(Count)) == 8;
}

/* The PHY sends everything back, without a partner. At first it garbles a frame now
 * and then, which the device counts as a checksum error: those do not count here. */
static BOOLEAN Loopback(void)
{
    const UCHAR *Data;
    double End, GiveUp;
    ULONG i;

    check(IgcWritePhy(&Hw, IGC_PHY_CONTROL, 0x4140), "the PHY refuses to loop back");
    IgcWrite(&Hw, IGC_CTRL, (IgcRead(&Hw, IGC_CTRL) & ~0x300) | IGC_CTRL_SLU |
                            IGC_CTRL_FRCSPD | IGC_CTRL_FRCDPX | 0x200 | 1);
    for (i = 0; i < 300 && !(IgcRead(&Hw, IGC_STATUS) & IGC_STATUS_LU); i++)
        IgcSleep(10);

    /* Go on after 300 ms without a loss, with no frame left on its way */
    IgcHwSetFilter(&Hw, FALSE, FALSE, TRUE, NULL, 0);
    GiveUp = Now() + 5;
    for (End = Now() + 0.3; Now() < End && Now() < GiveUp;)
    {
        Fill(TxBuffer(TxHead), Hw.MacAddress, 100, 0);
        Send(100);
        if (Receive(&Data, 5))
        {
            Next();
        }
        else
        {
            while (Receive(&Data, 50))
                Next();
            End = Now() + 0.3;
        }
    }
    check(Now() < GiveUp, "the loop does not become reliable");
    IgcHwUpdateStatistics(&Hw);
    memset(&Hw.Statistics, 0, sizeof(Hw.Statistics));
    return (IgcRead(&Hw, IGC_STATUS) & IGC_STATUS_LU) != 0;
}

static VOID TestFrames(void)
{
    static const UCHAR Broadcast[6] = { 255, 255, 255, 255, 255, 255 };
    static const UCHAR Stranger[6] = { 2, 1, 2, 3, 4, 5 };
    static const UCHAR Group[6] = { 1, 0, 0x5E, 1, 2, 3 };
    const UCHAR *Data;
    ULONG i, Length, Got;

    IgcHwSetFilter(&Hw, FALSE, FALSE, TRUE, NULL, 0);
    for (Length = 60; Length <= 1518; Length += Length < 80 || Length > 1500 ? 1 : 37)
    {
        i = TxHead;
        Fill(TxBuffer(i), Hw.MacAddress, Length, Length);
        Send(Length);
        Got = Receive(&Data, 200);
        check(Got == Length, "sent %u bytes, received %u", Length, Got);
        if (Got == 0)
            return;
        check(!memcmp(Data, TxBuffer(i), Length), "%u bytes: other contents", Length);
        check(TxRing[i].Status & IGC_TXD_STATUS_DONE, "%u bytes: not reported as sent", Length);
        Next();
    }

#define FILTER(To, Expected, What) \
    Fill(TxBuffer(TxHead), To, 100, 1); Send(100); Got = Receive(&Data, 20); \
    check((Got != 0) == Expected, What); if (Got) Next();
    FILTER(Broadcast, TRUE, "no broadcast");
    FILTER(Stranger, FALSE, "received a frame for somebody else");
    FILTER(Group, FALSE, "received a multicast that nobody asked for");
    IgcHwSetFilter(&Hw, FALSE, FALSE, FALSE, Group, 1);
    FILTER(Group, TRUE, "no multicast");
    FILTER(Broadcast, FALSE, "received a broadcast that nobody asked for");
    IgcHwSetFilter(&Hw, FALSE, TRUE, FALSE, NULL, 0);
    FILTER(Group, TRUE, "no multicast with all of them asked for");
    FILTER(Stranger, FALSE, "received a frame for somebody else");
    IgcHwSetFilter(&Hw, TRUE, FALSE, FALSE, NULL, 0);
    FILTER(Stranger, TRUE, "not promiscuous");
    IgcHwSetFilter(&Hw, FALSE, FALSE, TRUE, NULL, 0);
#undef FILTER
}

static VOID TestInterrupts(void)
{
    const UCHAR *Data;
    int i, Got = 0;
    ULONG Causes;

    while (Interrupted(0));
    IgcHwEnableInterrupts(&Hw);
    IgcHwTriggerInterrupt(&Hw);
    check(Interrupted(100), "no interrupt on request");
    check(!Interrupted(20), "a second one, although masked");
    for (i = 0; i < 50; i++)
    {
        Causes = IgcRead(&Hw, IGC_ICR);
        check(Hw.MsiX || (Causes & IGC_ICR_INT_ASSERTED), "causes 0x%08x: not ours?", Causes);
        IgcHwUnmaskQueues(&Hw);
        Fill(TxBuffer(TxHead), Hw.MacAddress, 200, i);
        Send(200);
        Got += Interrupted(100);
        if (Receive(&Data, 100))
            Next();
        Interrupted(1);
    }
    check(Got == 50, "%d interrupts for 50 frames", Got);
    IgcHwDisableInterrupts(&Hw);
    while (Interrupted(5));
    IgcHwTriggerInterrupt(&Hw);
    check(!Interrupted(20), "an interrupt while disabled");
}

static VOID TestSpeed(void)
{
    const ULONG Frames = 200000, Length = 1514;
    ULONG Sent = 0, Received = 0, Tail = TxHead, Wrong = 0, i;
    double Begin = Now(), Seconds;

    for (i = 0; i < RING; i++)
        Fill(TxBuffer(i), Hw.MacAddress, Length, i);
    while (Received < Frames && Now() < Begin + 10)
    {
        while (Sent < Frames && (TxHead + 1) % RING != Tail)
        {
            memcpy(TxBuffer(TxHead) + 14, &Sent, 4);
            Send(Length);
            Sent++;
        }
        while (Tail != TxHead && (TxRing[Tail].Status & IGC_TXD_STATUS_DONE))
            Tail = (Tail + 1) % RING;
        while (RxRing[RxNext].CommandLength & IGC_RXD_STATUS_DONE)
        {
            __sync_synchronize();
            if (memcmp(RxBuffer(RxNext) + 14, &Received, 4) ||
                (RxRing[RxNext].Status & 0xFFFF) != Length)
                Wrong++;
            Next();
            Received++;
        }
    }
    Seconds = Now() - Begin;
    printf("%u frames in %.2f s, %.0f Mb/s\n", Received, Seconds, Received * 8e-6 * Length / Seconds);
    check(Received == Frames && Wrong == 0, "%u of %u frames, %u wrong", Received, Frames, Wrong);
}

int main(int Count, char **Arguments)
{
    struct vfio_group_status Group = { .argsz = sizeof(Group) };
    struct vfio_region_info Region = { .argsz = sizeof(Region), .index = VFIO_PCI_BAR0_REGION_INDEX };
    struct vfio_region_info Config = { .argsz = sizeof(Config), .index = VFIO_PCI_CONFIG_REGION_INDEX };
    struct vfio_iommu_type1_dma_map Map = { .argsz = sizeof(Map) };
    struct { struct vfio_irq_set Set; int Event; } Irq;
    char Path[256], Link[256];
    int Container, GroupFile, Device, i;
    unsigned Mac[6];
    USHORT Command, Phy;
    ssize_t Length;

    if (Count < 2)
        return fprintf(stderr, "usage: %s <PCI address> [MAC address [msi]]\n", Arguments[0]), 2;
    snprintf(Path, sizeof(Path), "/sys/bus/pci/devices/%s/iommu_group", Arguments[1]);
    Length = readlink(Path, Link, sizeof(Link) - 1);
    require(Length > 0, Path);
    Link[Length] = 0;
    snprintf(Path, sizeof(Path), "/dev/vfio/%s", strrchr(Link, '/') + 1);

    require((Container = open("/dev/vfio/vfio", O_RDWR)) >= 0, "/dev/vfio/vfio");
    require((GroupFile = open(Path, O_RDWR)) >= 0, Path);
    require(!ioctl(GroupFile, VFIO_GROUP_GET_STATUS, &Group) &&
            (Group.flags & VFIO_GROUP_FLAGS_VIABLE), "group");
    require(!ioctl(GroupFile, VFIO_GROUP_SET_CONTAINER, &Container), "container");
    require(!ioctl(Container, VFIO_SET_IOMMU, VFIO_TYPE1_IOMMU), "IOMMU");
    require((Device = ioctl(GroupFile, VFIO_GROUP_GET_DEVICE_FD, Arguments[1])) >= 0, "device");
    require(!ioctl(Device, VFIO_DEVICE_GET_REGION_INFO, &Region), "registers");
    require(!ioctl(Device, VFIO_DEVICE_GET_REGION_INFO, &Config), "configuration");
    Hw.Registers = mmap(NULL, Region.size, PROT_READ | PROT_WRITE, MAP_SHARED, Device, Region.offset);
    require(Hw.Registers != MAP_FAILED, "registers");

    Memory = mmap(NULL, DMA_LENGTH, PROT_READ | PROT_WRITE,
                  MAP_SHARED | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    require(Memory != MAP_FAILED, "memory");
    Map.flags = VFIO_DMA_MAP_FLAG_READ | VFIO_DMA_MAP_FLAG_WRITE;
    Map.vaddr = (uintptr_t)Memory;
    Map.iova = DMA_BASE;
    Map.size = DMA_LENGTH;
    require(!ioctl(Container, VFIO_IOMMU_MAP_DMA, &Map), "DMA");

    require(pread(Device, &Command, 2, Config.offset + PCI_COMMAND) == 2, "command");
    Command |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
    require(pwrite(Device, &Command, 2, Config.offset + PCI_COMMAND) == 2, "command");

    Event = eventfd(0, EFD_NONBLOCK);
    memset(&Irq, 0, sizeof(Irq));
    Irq.Set.argsz = sizeof(Irq);
    Irq.Set.flags = VFIO_IRQ_SET_DATA_EVENTFD | VFIO_IRQ_SET_ACTION_TRIGGER;
    Hw.MsiX = Count < 4;
    Irq.Set.index = Hw.MsiX ? VFIO_PCI_MSIX_IRQ_INDEX : VFIO_PCI_MSI_IRQ_INDEX;
    Irq.Set.count = 1;
    memcpy(Irq.Set.data, &Event, sizeof(Event));
    require(!ioctl(Device, VFIO_DEVICE_SET_IRQS, &Irq), "interrupt");

    TxRing = (volatile IGC_DESCRIPTOR *)Memory;
    RxRing = (volatile IGC_DESCRIPTOR *)(Memory + 0x2000);
    Hw.TxRing = Bus((UCHAR *)TxRing);
    Hw.RxRing = Bus((UCHAR *)RxRing);
    Hw.TxCount = Hw.RxCount = RING;

    check(IgcHwInitialize(&Hw), "initialization failed");
    printf("address %02x:%02x:%02x:%02x:%02x:%02x, PHY 0x%08x, status 0x%08x\n",
           Hw.MacAddress[0], Hw.MacAddress[1], Hw.MacAddress[2], Hw.MacAddress[3],
           Hw.MacAddress[4], Hw.MacAddress[5], Hw.PhyId, IgcRead(&Hw, IGC_STATUS));
    if (Count > 2 && sscanf(Arguments[2], "%x:%x:%x:%x:%x:%x", &Mac[0], &Mac[1], &Mac[2],
                            &Mac[3], &Mac[4], &Mac[5]) == 6)
        for (i = 0; i < 6; i++)
            check(Hw.MacAddress[i] == Mac[i], "byte %d of the address is wrong", i);
    check((Hw.PhyId & 0xFFFFFC00) == 0x67C9DC00, "not the PHY of an I225 or I226");

    /* Twice: it has to survive its own reset */
    for (i = 0; i < 2; i++)
    {
        Start();
        IgcHwCheckLink(&Hw);
        printf("link %s %u\n", Hw.LinkUp ? "up" : "down", Hw.Speed);
        check(IgcReadPhy(&Hw, IGC_PHY_MULTIGBT_AN_CTRL, &Phy) && (Phy & IGC_2500T_FD_CAPS),
              "2.5 Gb/s is not advertised");
        check(IgcReadPhy(&Hw, IGC_PHY_CONTROL, &Phy) && (Phy & IGC_MII_CR_AUTO_NEG_EN),
              "no autonegotiation: 0x%04x", Phy);
        check(Loopback(), "no link in loopback, status 0x%08x", IgcRead(&Hw, IGC_STATUS));
        TestFrames();
        TestInterrupts();
        TestSpeed();
        IgcHwUpdateStatistics(&Hw);
        check(Hw.Statistics.ReceiveErrors == 0 && Hw.Statistics.ReceiveMissed == 0,
              "receive errors %llu, missed %llu",
              (unsigned long long)Hw.Statistics.ReceiveErrors,
              (unsigned long long)Hw.Statistics.ReceiveMissed);
        IgcHwStop(&Hw);
        check(!(IgcRead(&Hw, IGC_RCTL) & IGC_RCTL_EN), "still receiving after the stop");
    }

    /* As when a driver is unloaded and loaded again, also with the bus master off */
    for (i = 0; i < 12; i++)
    {
        double Begin;

        if (i & 1)
            IgcHwStop(&Hw);
        Command &= ~(PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
        if (i & 2)
            require(pwrite(Device, &Command, 2, Config.offset + PCI_COMMAND) == 2, "command");
        usleep(250000);
        Command |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
        require(pwrite(Device, &Command, 2, Config.offset + PCI_COMMAND) == 2, "command");

        Hw.SemaphoreCleared = FALSE;
        Hw.PhyId = 0;
        Begin = Now();
        check(IgcHwInitialize(&Hw), "round %d: initialization failed, status 0x%08x", i,
              IgcRead(&Hw, IGC_STATUS));
        printf("round %d: initialized in %.0f ms, PHY 0x%08x\n", i, (Now() - Begin) * 1e3, Hw.PhyId);
        Start();
        check(Loopback(), "round %d: no link in loopback", i);
        TestFrames();
        IgcHwStop(&Hw);
    }

    IgcHwQuiesce(&Hw);
    ioctl(Device, VFIO_DEVICE_RESET);

    printf("%d checks, %d failures\n", Checks, Failures);
    return Failures != 0;
}
