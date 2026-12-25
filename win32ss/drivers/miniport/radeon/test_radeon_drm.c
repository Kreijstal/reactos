/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the miniport glue of the KMS subset (radeon_drm.c): the
 * handover from the CP0 probe, the IB pool and heap placement, the IOCTL
 * and its lock, user mappings in the calling process and the cleanup when
 * a buffer owner exits, and the GART: its registers, its table, its
 * self-test and GTT buffers in system pages. The ring runs on the CP model
 * of test_drm.c, which reaches GTT pages through the table.
 *
 *   cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I. \
 *      test_radeon_drm.c drm/rdrm.c drm/rdrm_info.c drm/evergreen_cs.c \
 *      drm/radeon_cs_util.c -o "$TMPDIR/rdrm" -Wno-sign-compare \
 *      -Wno-unused-parameter -Wno-unused-function -Wno-multichar && "$TMPDIR/rdrm"
 */
#define TEST_DRM_NO_MAIN
#include "test_drm.c"

/* The kernel and video port interface radeon_drm.c uses. */
typedef void *PVOID, *HANDLE;
typedef unsigned char BOOLEAN;
typedef long NTSTATUS;
typedef ULONG VP_STATUS;
typedef uintptr_t ULONG_PTR;
typedef size_t SIZE_T;
typedef union { struct { ULONG LowPart; long HighPart; } u; long long QuadPart; } PHYSICAL_ADDRESS;
typedef struct { VP_STATUS Status; ULONG_PTR Information; } STATUS_BLOCK, *PSTATUS_BLOCK;
typedef struct
{
    ULONG IoControlCode;
    PSTATUS_BLOCK StatusBlock;
    PVOID InputBuffer;
    ULONG InputBufferLength;
    PVOID OutputBuffer;
    ULONG OutputBufferLength;
} VIDEO_REQUEST_PACKET, *PVIDEO_REQUEST_PACKET;
typedef struct { int Held, Initialized; } KMUTEX;
#define VOID void
#define NTAPI
#define FALSE 0
#define NO_ERROR 0u
#define ERROR_DEV_NOT_EXIST 55u
#define ERROR_INVALID_PARAMETER 87u
#define MAXULONG 0xffffffffu
#define NT_SUCCESS(Status) ((Status) >= 0)
#define UNREFERENCED_PARAMETER(P) ((void)(P))
#define RtlZeroMemory(P, N) memset((P), 0, (N))
#define NtCurrentProcess() ((HANDLE)(intptr_t)-1)
#define VIDEO_MEMORY_SPACE_MEMORY 0x00u
#define VIDEO_MEMORY_SPACE_USER_MODE 0x02u
#define VIDEO_MEMORY_SPACE_P6CACHE 0x08u
enum { NonPagedPool, PagedPool };
enum { Executive };
enum { KernelMode };
typedef VOID (*PCREATE_PROCESS_NOTIFY_ROUTINE)(HANDLE, HANDLE, BOOLEAN);

#define FB_PHYSICAL 0xe0000000ll
#define BAR_BYTES VRAM_BYTES
#define WINDOW (32u << 20)
#define USER_BASE 0x10000000ull

static unsigned long long Pid = 7;
static PCREATE_PROCESS_NOTIFY_ROUTINE Notify;
static int NotifyFails, BaseFails, Locks;
static unsigned BaseFailAt; /* fail this mapping, counting from 1 */
static unsigned Maps, Unmaps, Bases, Freed;
static unsigned long long UnmapPid;
static PVOID UnmapAt;
static char KernelLog[4096];
static unsigned GartWalks, GartMisses;
static int GartBroken; /* the walk never finds a valid entry */

#define TRUE 1
enum { UserMode = 1 };
enum { MmNonCached, MmCached };
enum { NormalPagePriority = 16 };
typedef ULONG_PTR PFN_NUMBER, *PPFN_NUMBER;
#define EXCEPTION_EXECUTE_HANDLER 1
#define _SEH2_TRY if (1)
#define _SEH2_EXCEPT(Filter) else if ((void)(Filter), 0)
#define _SEH2_END

/* System memory for the GART: pages handed out scattered, at a fake
 * physical address above 4 GiB. An MDL owns a list of them. */
#define SYS_PAGES 2048u
#define SYS_PA 0x2340000000ull
typedef struct { ULONG Bytes; unsigned Id; PFN_NUMBER Pfn[]; } MDL, *PMDL;
static unsigned char (*SysRam)[4096];
static unsigned char SysUsed[SYS_PAGES];
static unsigned SysLive, MdlFails, MdlShort, MdlIds, UserMaps, UserUnmaps, UserMapFails;
static unsigned long long UserMapPid;

static void *
SysPage(ULONGLONG Physical)
{
    ULONGLONG Page = (Physical - SYS_PA) >> 12;
    CHECK(Physical >= SYS_PA && Page < SYS_PAGES && SysUsed[Page]);
    return SysRam[Page] + (Physical & 0xfff);
}

static PMDL
MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS Low, PHYSICAL_ADDRESS High, PHYSICAL_ADDRESS Skip,
                        SIZE_T Bytes, int Cache, ULONG Flags)
{
    ULONG i, Pages = (ULONG)(Bytes >> 12), At = 7;
    PMDL Mdl;
    CHECK(!Low.QuadPart && High.QuadPart == 0xffffffffffll && !Skip.QuadPart);
    CHECK(Cache == MmCached && !Flags && Bytes && !(Bytes & 4095));
    if (MdlFails)
    {
        --MdlFails;
        return NULL;
    }
    if (MdlShort)
        --Pages; /* MmAllocatePagesForMdl may return less */
    Mdl = calloc(1, sizeof(*Mdl) + Pages * sizeof(PFN_NUMBER));
    CHECK(Mdl);
    Mdl->Bytes = Pages << 12;
    Mdl->Id = ++MdlIds;
    for (i = 0; i < Pages; ++i)
    {
        while (SysUsed[At % SYS_PAGES])
            At += 37; /* scattered, never two neighbours in order */
        At %= SYS_PAGES;
        SysUsed[At] = 1;
        memset(SysRam[At], 0, 4096); /* MmAllocatePagesForMdlEx zeroes */
        Mdl->Pfn[i] = (PFN_NUMBER)((SYS_PA >> 12) + At);
        ++SysLive;
    }
    if (MdlShort)
        MdlShort = 0;
    return Mdl;
}

#define MmGetMdlByteCount(Mdl) ((Mdl)->Bytes)
#define MmGetMdlPfnArray(Mdl) ((Mdl)->Pfn)

static void
MmFreePagesFromMdl(PMDL Mdl)
{
    ULONG i;
    for (i = 0; i < Mdl->Bytes >> 12; ++i)
    {
        ULONGLONG Page = Mdl->Pfn[i] - (SYS_PA >> 12);
        CHECK(Page < SYS_PAGES && SysUsed[Page]);
        memset(SysRam[Page], 0xdd, 4096);
        SysUsed[Page] = 0;
        --SysLive;
    }
    Mdl->Bytes = 0;
}

static void
ExFreePool(void *Pointer)
{
    PMDL Mdl = Pointer;
    CHECK(!Mdl->Bytes); /* the pages went first */
    free(Mdl);
}

/* Kernel mappings are real for one page (the self-test); user ones name
 * the process and the MDL. */
static PVOID
MmMapLockedPagesSpecifyCache(PMDL Mdl, int Mode, int Cache, PVOID Base, BOOLEAN BugCheck, ULONG Priority)
{
    CHECK(Cache == MmCached && !Base && !BugCheck && Priority == NormalPagePriority);
    if (Mode == KernelMode)
    {
        CHECK(Mdl->Bytes == 4096);
        return SysPage((ULONGLONG)Mdl->Pfn[0] << 12);
    }
    CHECK(Mode == UserMode);
    if (UserMapFails)
        return NULL; /* raised in the kernel */
    ++UserMaps;
    return (PVOID)(uintptr_t)(0x100000000000ull + (Pid << 32) + ((ULONGLONG)Mdl->Id << 20));
}

static void MmUnmapLockedPages(PVOID Address, PMDL Mdl);

static void
DbgPrint(const char *Format, ...)
{
    va_list Args;
    va_start(Args, Format);
    vsnprintf(KernelLog, sizeof(KernelLog), Format, Args);
    va_end(Args);
}

static void *
ExAllocatePoolZero(int Pool, SIZE_T Bytes, ULONG Tag)
{
    CHECK(Pool == NonPagedPool && Tag == 'MrdR');
    return calloc(1, Bytes);
}

static void *
ExAllocatePoolWithTag(int Pool, SIZE_T Bytes, ULONG Tag)
{
    CHECK(Pool == PagedPool && Tag == 'MrdR');
    return malloc(Bytes);
}

static void
ExFreePoolWithTag(void *Pointer, ULONG Tag)
{
    CHECK(Tag == 'MrdR');
    free(Pointer);
}

static void
KeInitializeMutex(KMUTEX *Mutex, ULONG Level)
{
    CHECK(!Level);
    Mutex->Held = 0;
    Mutex->Initialized = 1;
}

static NTSTATUS
KeWaitForSingleObject(KMUTEX *Mutex, int Reason, int Mode, BOOLEAN Alertable, void *Timeout)
{
    CHECK(Mutex->Initialized && !Mutex->Held && Reason == Executive && Mode == KernelMode &&
          !Alertable && !Timeout);
    Mutex->Held = 1;
    ++Locks;
    return 0;
}

static long
KeReleaseMutex(KMUTEX *Mutex, BOOLEAN Wait)
{
    CHECK(Mutex->Held && !Wait);
    Mutex->Held = 0;
    return 0;
}

static ULONGLONG
KeQueryInterruptTime(void)
{
    return (ULONGLONG)OpNow(NULL) * 10;
}

/* The GPU model runs while the driver waits. */
static void
VideoPortStallExecution(ULONG Us)
{
    OpPause(NULL, Us);
    GpuStep();
}

static HANDLE
PsGetCurrentProcessId(void)
{
    return (HANDLE)(uintptr_t)Pid;
}

static NTSTATUS
PsSetCreateProcessNotifyRoutine(PCREATE_PROCESS_NOTIFY_ROUTINE Routine, BOOLEAN Remove)
{
    CHECK(!Remove && !Notify);
    if (NotifyFails)
        return -1;
    Notify = Routine;
    return 0;
}

static PVOID
VideoPortGetDeviceBase(PVOID Hw, PHYSICAL_ADDRESS Address, ULONG Bytes, unsigned char Space)
{
    long long Offset = Address.QuadPart - FB_PHYSICAL;
    CHECK(Hw == (PVOID)&Pid && Space == VIDEO_MEMORY_SPACE_MEMORY);
    CHECK(Offset >= WINDOW && Offset + Bytes <= BAR_BYTES);
    ++Bases;
    return BaseFails || Bases == BaseFailAt ? NULL : (char *)Vram + Offset;
}

static void
VideoPortFreeDeviceBase(PVOID Hw, PVOID Base)
{
    CHECK(Hw == (PVOID)&Pid && Base);
    ++Freed;
}

/* A user mapping: the address encodes the process and the VRAM offset. */
static VP_STATUS
VideoPortMapMemory(PVOID Hw, PHYSICAL_ADDRESS Address, ULONG *Length, ULONG *Space, PVOID *Mapped)
{
    long long Offset = Address.QuadPart - FB_PHYSICAL;
    CHECK(Hw == (PVOID)&Pid && *Mapped == NtCurrentProcess());
    CHECK(*Space == (VIDEO_MEMORY_SPACE_MEMORY | VIDEO_MEMORY_SPACE_USER_MODE |
                     VIDEO_MEMORY_SPACE_P6CACHE));
    CHECK(Offset >= WINDOW && !(Offset & 4095) && *Length && Offset + *Length <= BAR_BYTES);
    ++Maps;
    if (MapFails)
        return ERROR_INVALID_PARAMETER;
    *Mapped = (PVOID)(uintptr_t)(USER_BASE + (Pid << 32) + Offset);
    return NO_ERROR;
}

static VP_STATUS
VideoPortUnmapMemory(PVOID Hw, PVOID Address, HANDLE Process)
{
    CHECK(Hw == (PVOID)&Pid && Process == NtCurrentProcess());
    ++Unmaps;
    UnmapAt = Address;
    UnmapPid = Pid;
    return NO_ERROR;
}

static void
MmUnmapLockedPages(PVOID Address, PMDL Mdl)
{
    if ((uintptr_t)Address - 0x100000000000ull < 0x100000000000ull)
    {
        CHECK((uintptr_t)Address == 0x100000000000ull + (Pid << 32) + ((ULONGLONG)Mdl->Id << 20));
        ++UserUnmaps;
        UserMapPid = Pid;
        return;
    }
    CHECK(Address == SysPage((ULONGLONG)Mdl->Pfn[0] << 12));
}

#define GartRead(P) (*(P))
#define GartWrite(P, V) HostWrite(P, V)
#define GartBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#include "gart.c"
#include "radeon_drm.c"

static RADEON_DRM_SETUP Setup;
static STATUS_BLOCK Status;
static VIDEO_REQUEST_PACKET Vrp;

/* The miniport's present, as RadeonStartDrm passes it. */
static ULONGLONG PresentSource;
static ULONG PresentPitch, PresentCount;
static LONG PresentX, PresentY;
static RDRM_RECT PresentFirst;
static PVOID PresentContext;
static int PresentReturns;

static int
TestPresent(PVOID HwDeviceExtension, ULONGLONG Source, ULONG Pitch, LONG X, LONG Y,
            const RDRM_RECT *Rects, ULONG Count)
{
    PresentContext = HwDeviceExtension;
    PresentSource = Source;
    PresentPitch = Pitch;
    PresentX = X;
    PresentY = Y;
    PresentCount = Count;
    PresentFirst = Rects[0];
    return PresentReturns;
}

/* As the CP0 probe hands ring 0 over: running, no IB slots. */
static void
Handover(void)
{
    Fresh();
    Cp.Hook = NULL;
    Ring.Ib = NULL;
    Ring.IbVa = 0;
    Ring.Slots = Ring.SlotDwords = 0;
    Notify = NULL;
    RadeonDrmInstance = NULL;
    NotifyFails = BaseFails = Locks = 0;
    Maps = Unmaps = Bases = Freed = 0;
    UserMaps = UserUnmaps = GartWalks = GartMisses = 0;
    BaseFailAt = 0;
    GartBroken = 0;
    Pid = 7;
    memset(&Setup, 0, sizeof(Setup));
    Setup.HwDeviceExtension = &Pid;
    Setup.FbPhysical.QuadPart = FB_PHYSICAL;
    Setup.FbBarLength = BAR_BYTES;
    Setup.Window = WINDOW;
    Setup.VramBase = VRAM_VA;
    Setup.Usable = 448ull << 20;
    Setup.Cp = &Ring;
    Setup.DeviceId = 0x990d;
    Setup.Family = CHIP_ARUBA;
    Setup.GbAddrConfig = 0x12010001;
    Setup.BackendMap = 0x10;
    /* MC_VM_FB_LOCATION for VRAM at VRAM_VA, and the VM as firmware left
     * it on the ASUS: L1 TLB and L2 off, no contexts. */
    Regs[0x2024 / 4] = (ULONG)((VRAM_VA + VRAM_BYTES - 1) >> 24 << 16 | (VRAM_VA >> 24));
    Regs[0x2064 / 4] = 0x500;
    Regs[0x1400 / 4] = 0x0605ce02;
    Regs[0x1408 / 4] = 0x00100000;
}

/* One request through IOCTL_RADEON_DRM, as the display driver sends it. */
static int
Ioctl(RADEON_DRM *Drm, u32 Command, void *Payload, u32 Size, VP_STATUS *Result)
{
    RDRM_HEADER H = {RDRM_PROTOCOL, Command, Size, 0};
    memset(Message, 0xa5, sizeof(Message));
    memcpy(Message, &H, sizeof(H));
    memcpy(Message + sizeof(H), Payload, Size);
    Status.Information = 99;
    Vrp.StatusBlock = &Status;
    Vrp.InputBuffer = Vrp.OutputBuffer = Message;
    Vrp.InputBufferLength = sizeof(H) + Size;
    Vrp.OutputBufferLength = sizeof(Message);
    *Result = RadeonDrmIoctl(Drm, &Vrp);
    if (*Result != NO_ERROR)
    {
        CHECK(!Status.Information);
        return 1;
    }
    memcpy(&H, Message, sizeof(H));
    CHECK(Status.Information == sizeof(H) + H.Size);
    memcpy(Payload, Message + sizeof(H), H.Size);
    return H.Result;
}

static void
CreateTests(void)
{
    RADEON_DRM *Drm;
    int Field;
    /* Each missing piece leaves the ring as handed over and nothing held. */
    for (Field = 0; Field < 6; ++Field)
    {
        Handover();
        switch (Field)
        {
        case 0: Ring.Running = 0; break;
        case 1: Setup.FbBarLength = WINDOW + (16u << 20); break; /* no room after the pool */
        case 2: Setup.Usable = WINDOW; break;
        case 3: BaseFails = 1; break;
        case 4: NotifyFails = 1; break;
        case 5: Ring.Slots = 1; break;                           /* already handed out */
        }
        CHECK(!RadeonDrmCreate(&Setup));
        CHECK(Ring.Slots == (Field == 5) && !Ring.Ib && !Notify && !RadeonDrmInstance);
        CHECK(Freed == (Field == 4));
    }
    Handover();
    Drm = RadeonDrmCreate(&Setup);
    CHECK(Drm && Notify && RadeonDrmInstance == Drm && Bases == 1 && !Freed);
    CHECK(Ring.Ib == Vram + WINDOW / 4 && Ring.IbVa == VRAM_VA + WINDOW);
    CHECK(Ring.Slots == RDRM_IB_SLOTS && Ring.SlotDwords == RDRM_MAX_IB_DWORDS);
    CHECK(Drm->Device.Ready && Drm->Device.HeapStart == WINDOW + RADEON_DRM_IB_BYTES &&
          Drm->Device.HeapEnd == BAR_BYTES && Drm->Device.VramBase == VRAM_VA);
    CHECK(Drm->Device.Config.GbAddrConfig == 0x12010001 && Drm->Device.Config.BackendMap == 0x10 &&
          Drm->Device.Config.DeviceId == 0x990d && Drm->Device.Config.Family == CHIP_ARUBA);
    CHECK(strstr(KernelLog, "KMS subset ready"));
    /* One adapter: a second handover is refused. */
    Ring.Slots = 0;
    CHECK(!RadeonDrmCreate(&Setup));
    free(Drm);
    puts("radeon_drm: handover, IB pool past the window, heap to BAR end, refusals undo everything");
}

static void
IoctlTests(void)
{
    RDRM_INFO Info = {RADEON_INFO_DEVICE_ID, 0, 0};
    RDRM_GEM_CREATE C;
    RDRM_GEM_MMAP M;
    RDRM_GEM_ARGS A;
    RDRM_CS_CHUNK Cs[4];
    u32 *Words = (u32 *)Cs, Handle;
    VP_STATUS Result;
    RADEON_DRM *Drm;

    Handover();
    CHECK(Ioctl(NULL, RDRM_CMD_INFO, &Info, sizeof(Info), &Result) && Result == ERROR_DEV_NOT_EXIST);
    Drm = RadeonDrmCreate(&Setup);
    CHECK(Drm);
    CHECK(Ioctl(Drm, RDRM_CMD_INFO, &Info, sizeof(Info), &Result) == 0 && Result == NO_ERROR);
    CHECK(Info.Value == 0x990d && Locks == 1 && !Drm->Lock.Held);
    /* Too short for a header, or no buffer: refused before the lock. */
    Vrp.InputBufferLength = sizeof(RDRM_HEADER) - 1;
    CHECK(RadeonDrmIoctl(Drm, &Vrp) == ERROR_INVALID_PARAMETER && !Status.Information);
    Vrp.InputBuffer = NULL;
    Vrp.InputBufferLength = sizeof(Message);
    CHECK(RadeonDrmIoctl(Drm, &Vrp) == ERROR_INVALID_PARAMETER && Locks == 1);
    /* A malformed request is refused after the lock, which is released. */
    {
        RDRM_HEADER H = {RDRM_PROTOCOL + 1, RDRM_CMD_INFO, 0, 0};
        memcpy(Message, &H, sizeof(H));
        Vrp.InputBuffer = Message;
        Vrp.InputBufferLength = sizeof(H);
        CHECK(RadeonDrmIoctl(Drm, &Vrp) == ERROR_INVALID_PARAMETER && Locks == 2 && !Drm->Lock.Held);
    }

    /* Process 7 maps a buffer write-combined in its own address space. */
    memset(&C, 0, sizeof(C));
    C.Size = 1 << 20;
    C.Alignment = 4096;
    C.InitialDomain = RADEON_GEM_DOMAIN_VRAM;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == 0 && C.Handle);
    Handle = C.Handle;
    memset(&M, 0, sizeof(M));
    M.Handle = Handle;
    M.Size = C.Size;
    MapFails = 1;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) < 0 && Maps == 1);
    MapFails = 0;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) == 0 && Maps == 2);
    CHECK(M.Address == USER_BASE + (7ull << 32) + Drm->Device.HeapStart);
    /* Process 9 sees none of it. */
    Pid = 9;
    memset(&A, 0, sizeof(A));
    A.Handle = Handle;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_BUSY, &A, sizeof(A), &Result) == -RDRM_ENOENT);
    /* A NOP command stream of process 7 runs on ring 0 from slot 0. */
    Pid = 7;
    Cs[0].Id = RADEON_CHUNK_ID_IB;
    Cs[0].Dwords = 2;
    Cs[1].Id = RADEON_CHUNK_ID_RELOCS;
    Cs[1].Dwords = 4;
    Cs[2].Id = RADEON_CHUNK_ID_FLAGS;
    Cs[2].Dwords = 3;
    {
        u32 Request[2 + 6 + 2 + 4 + 3] = {3, 0};
        RDRM_CS_REPLY *Reply = (RDRM_CS_REPLY *)Request;
        u32 Signaled = Drm->Device.Signaled;
        memcpy(Request + 2, Words, sizeof(RDRM_CS_CHUNK) * 3);
        Request[8] = 0xc0001000u; /* NOP */
        Request[9] = 0;
        Request[10] = Handle;
        Request[11] = RADEON_GEM_DOMAIN_VRAM;
        Request[12] = 0;
        Request[13] = 0;
        Request[14] = RADEON_CS_KEEP_TILING_FLAGS;
        Request[15] = RADEON_CS_RING_GFX;
        Request[16] = 0;
        CHECK(Ioctl(Drm, RDRM_CMD_CS, Request, sizeof(Request), &Result) == 0);
        CHECK(Reply->Sequence == Signaled + 1 && Vram[WINDOW / 4] == 0xc0001000u);
        A.Handle = Handle;
        while (Ioctl(Drm, RDRM_CMD_GEM_WAIT_IDLE, &A, sizeof(A), &Result) == -RDRM_EBUSY)
            ;
        CHECK(Drm->Device.Signaled == Signaled + 1 && Drm->Device.Stats.Submitted == 1);
    }
    /* PRESENT reaches the miniport with the buffer's GPU address; without
     * a miniport present it is refused. */
    {
        u32 Request[(sizeof(RDRM_PRESENT) + sizeof(RDRM_RECT)) / 4];
        RDRM_PRESENT *P = (RDRM_PRESENT *)Request;
        RDRM_RECT R = {110, 220, 130, 240};
        P->Handle = Handle;
        P->Pitch = 4096;
        P->Width = 64;
        P->Height = 64;
        P->X = 100;
        P->Y = 200;
        P->Count = 1;
        P->Reserved = 0;
        memcpy(P + 1, &R, sizeof(R));
        CHECK(Ioctl(Drm, RDRM_CMD_PRESENT, Request, sizeof(Request), &Result) == -RDRM_ENODEV);
        Drm->Setup.Present = TestPresent;
        PresentReturns = 0;
        CHECK(Ioctl(Drm, RDRM_CMD_PRESENT, Request, sizeof(Request), &Result) == 0);
        CHECK(PresentContext == &Pid && PresentSource == VRAM_VA + Drm->Device.HeapStart &&
              PresentPitch == 4096 && PresentX == 100 && PresentY == 200 && PresentCount == 1 &&
              !memcmp(&PresentFirst, &R, sizeof(R)));
        PresentReturns = -RDRM_EBUSY;
        CHECK(Ioctl(Drm, RDRM_CMD_PRESENT, Request, sizeof(Request), &Result) == -RDRM_EBUSY);
        CHECK(Drm->Device.Stats.Presents == 1);
    }

    /* Exits: process creation, another process and a second exit do
     * nothing; the owner's exit unmaps in the owner and frees. */
    Notify(NULL, (HANDLE)(uintptr_t)7, 1);
    Pid = 9;
    Notify(NULL, (HANDLE)(uintptr_t)9, 0);
    CHECK(!Unmaps && Drm->Device.Count == 1);
    Pid = 7;
    Locks = 0;
    Notify(NULL, (HANDLE)(uintptr_t)7, 0);
    CHECK(Unmaps == 1 && UnmapPid == 7 && UnmapAt == (PVOID)(uintptr_t)M.Address);
    CHECK(!Drm->Device.Count && !Drm->Device.Used && Locks == 1 && !Drm->Lock.Held);
    Notify(NULL, (HANDLE)(uintptr_t)7, 0);
    CHECK(Unmaps == 1);
    /* GEM_MUNMAP unmaps in the caller too. */
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == 0);
    M.Handle = C.Handle;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) == 0);
    {
        RDRM_GEM_MUNMAP U = {C.Handle, 0, M.Address};
        CHECK(Ioctl(Drm, RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), &Result) == 0);
    }
    CHECK(Unmaps == 2 && UnmapAt == (PVOID)(uintptr_t)M.Address);
    Notify(NULL, (HANDLE)(uintptr_t)7, 0);
    CHECK(Unmaps == 2 && !Drm->Device.Count);
    RadeonDrmInstance = NULL;
    Notify(NULL, (HANDLE)(uintptr_t)7, 0);
    free(Drm);
    puts("radeon_drm: IOCTL under the lock, caller-process mappings, NOP CS on ring 0, exit cleanup");
}

/* The memory controller's view, for the CP model: VRAM in the system
 * aperture, GTT through the context 0 table once the L1 TLB translates;
 * a page without a valid entry reads the fault default page. */

static ULONG *
GpuMemory(ULONGLONG Va)
{
    ULONGLONG Start = (ULONGLONG)Regs[0x155c / 4] << 12, End = ((ULONGLONG)Regs[0x157c / 4] << 12) | 0xfff;
    ULONGLONG Table = (ULONGLONG)Regs[0x153c / 4] << 12, Pte;
    if (Va >= VRAM_VA && Va < VRAM_VA + VRAM_BYTES)
        return Vram + (Va - VRAM_VA) / 4;
    if (Regs[0x2064 / 4] != 0x55b || !(Regs[0x1410 / 4] & 1) || Va < Start || Va > End)
        return NULL;
    CHECK(Table >= VRAM_VA && Table + RADEON_GART_TABLE_BYTES <= VRAM_VA + VRAM_BYTES);
    CHECK(Regs[0x1400 / 4] & 1); /* the L2 caches what the walk reads */
    ++GartWalks;
    Pte = ((ULONGLONG *)Vram)[(Table - VRAM_VA) / 8 + ((Va - Start) >> 12)];
    if ((Pte & 0x67) != 0x67 || GartBroken)
    {
        ++GartMisses;
        CHECK(Pte & 2); /* a dummy entry still names system memory */
        return SysPage(((ULONGLONG)Regs[0x1518 / 4] << 12) | (Va & 0xffc));
    }
    return SysPage((Pte & ~0xfffull) | (Va & 0xffc));
}

static int
GartHook(PM4_CP *C, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    ULONG *Src, *Dst;
    (void)C;
    (void)Ib;
    if (Op == 0x3d && N == 4) /* MEM_WRITE */
    {
        Dst = GpuMemory(P[0] | ((ULONGLONG)(P[1] & 0xff) << 32));
        if (!Dst)
            return PM4_ADDRESS;
        Dst[0] = P[2];
        Dst[1] = P[3];
        return PM4_DROP;
    }
    if (Op == 0x3b) /* COPY_DW memory to memory */
    {
        if (N != 5 || P[0] != 3)
            return PM4_FORMAT;
        Src = GpuMemory(P[1] | ((ULONGLONG)(P[2] & 0xff) << 32));
        Dst = GpuMemory(P[3] | ((ULONGLONG)(P[4] & 0xff) << 32));
        if (!Src || !Dst)
            return PM4_ADDRESS;
        *Dst = *Src;
        return PM4_OK;
    }
    return PM4_OPCODE;
}

/* The registers RadeonGartEnable may change, as Handover left them. */
static const ULONG GartTouched[] = {
    0x1400, 0x1404, 0x1408, 0x1410, 0x1430, 0x1518, 0x153c, 0x155c, 0x157c,
    0x2034, 0x2038, 0x203c, 0x2064, 0x15d4, 0x15d8, 0x15dc,
};

static void
GartTests(void)
{
    ULONG Before[sizeof(GartTouched) / sizeof(GartTouched[0])];
    const ULONGLONG Gtt = VRAM_VA - RADEON_GART_BYTES;
    const ULONGLONG TableOff = WINDOW + RADEON_DRM_IB_BYTES;
    ULONGLONG *Pte = (ULONGLONG *)((char *)Vram + TableOff), Dummy;
    RDRM_GEM_CREATE C;
    RDRM_GEM_MMAP M;
    RDRM_GEM_ARGS A;
    RDRM_INFO Info = {RADEON_INFO_GTT_USAGE, 0, 0};
    VP_STATUS Result;
    RADEON_DRM *Drm;
    RDRM_BO *Bo;
    PMDL Mdl;
    unsigned i, Case, Flushed;

    /* radeon_gtt_location: on the side with more room. */
    {
        ULONGLONG S, E;
        CHECK(RadeonGartPlace(0x0f2f0f00, &S, &E) == 0xf30000000ull &&
              S == 0xf00000000ull && E == 0xf2fffffffull); /* the ASUS: above */
        CHECK(RadeonGartPlace(0xf403f400, &S, &E) == Gtt);   /* here: below */
        CHECK(RadeonGartPlace(0x00ff0000, &S, &E) == 0x100000000ull && !S);
        CHECK(!RadeonGartPlace(0x0000ffff, &S, &E));         /* end below start */
    }

    /* Each way the GART cannot come up leaves the VM registers and system
     * memory as they were. A GART that fails keeps the KMS subset without
     * GTT; a self-test that hangs the CP takes the subset down. */
    for (Case = 0; Case < 7; ++Case)
    {
        Handover();
        Cp.Hook = GartHook;
        Setup.Gart = 1;
        for (i = 0; i < sizeof(Before) / sizeof(Before[0]); ++i)
            Before[i] = Regs[GartTouched[i] / 4];
        switch (Case)
        {
        case 0: MdlFails = 1; break;                                /* no dummy page */
        case 1: BaseFailAt = 2; break;                              /* no table mapping */
        case 2: MdlShort = 1; break;                                /* a short dummy page */
        case 3: Setup.FbBarLength = WINDOW + RADEON_DRM_IB_BYTES + (16u << 20); break; /* no room */
        case 4: Regs[0x2024 / 4] = 0x0f2f0f00; break;               /* VRAM not at VramBase */
        case 5: GartBroken = 1; break;                              /* the GPU misses the pages */
        case 6: GpuMode = GPU_STALL; break;                         /* the self-test hangs the CP */
        }
        Drm = RadeonDrmCreate(&Setup);
        for (i = 0; i < sizeof(Before) / sizeof(Before[0]); ++i)
            CHECK(Regs[GartTouched[i] / 4] == Before[i]);
        CHECK(!SysLive && !MdlFails && !MdlShort);
        CHECK(Bases == Freed + !!Drm + (Case == 1)); /* only the IB pool stays mapped */
        if (Case == 5)
            CHECK(strstr(KernelLog, "KMS subset ready") && GartMisses);
        if (Case == 6)
        {
            CHECK(!Drm && !Notify && !RadeonDrmInstance && !Ring.Slots && !Ring.Ib && Halted);
            continue;
        }
        CHECK(Drm && !RadeonDrmGart(Drm) && !Drm->Device.GttSize && !Drm->Gart.Table);
        CHECK(Drm->Device.HeapStart == TableOff && Drm->Device.Ready);
        RadeonDrmInstance = NULL;
        free(Drm);
    }
    GartBroken = 0;
    BaseFailAt = 0;

    /* Up: the registers as cayman_pcie_gart_enable sets them, VRAM as the
     * system aperture, the table at the heap start and the heap after it. */
    Handover();
    Cp.Hook = GartHook;
    Setup.Gart = 1;
    Flushed = Flushes;
    Drm = RadeonDrmCreate(&Setup);
    CHECK(Drm && RadeonDrmGart(Drm) && strstr(KernelLog, "GTT 1024M"));
    CHECK(Regs[0x2064 / 4] == 0x55b && Regs[0x1400 / 4] == 0x0005c603 && Regs[0x1404 / 4] == 3 &&
          Regs[0x1408 / 4] == 0x00130006 && Regs[0x1410 / 4] == 0x11 && !Regs[0x1430 / 4]);
    CHECK(Regs[0x155c / 4] == Gtt >> 12 && Regs[0x157c / 4] == (VRAM_VA - 1) >> 12 &&
          Regs[0x153c / 4] == (VRAM_VA + TableOff) >> 12);
    CHECK(Regs[0x2034 / 4] == VRAM_VA >> 12 && Regs[0x2038 / 4] == (VRAM_VA + VRAM_BYTES - 1) >> 12 &&
          Regs[0x203c / 4] == (VRAM_VA + TableOff + RADEON_GART_TABLE_BYTES) >> 12);
    Dummy = (ULONGLONG)Regs[0x1518 / 4] << 12;
    CHECK(SysLive == 1 && Dummy == (ULONGLONG)Drm->Dummy->Pfn[0] << 12 && Regs[0x1478 / 4] == 1);
    CHECK(Flushes > Flushed);
    CHECK(Drm->Device.GttBase == Gtt && Drm->Device.GttSize == RADEON_GART_BYTES);
    CHECK(Drm->Device.HeapStart == TableOff + RADEON_GART_VRAM_BYTES);
    /* The self-test ran on the CP through the table and left it empty. */
    CHECK(GartWalks >= 2 && !GartMisses && Vram[(TableOff + RADEON_GART_TABLE_BYTES) / 4] == 0x6a27c0deu);
    for (i = 0; i < RADEON_GART_PAGES; ++i)
        CHECK(Pte[i] == (Dummy | 2));

    /* A GTT buffer: scattered system pages, entered page by page. */
    memset(&C, 0, sizeof(C));
    C.Size = 3 * 4096;
    C.InitialDomain = RADEON_GEM_DOMAIN_GTT;
    Flushed = Flushes;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == 0);
    Bo = Drm->Device.Bos;
    CHECK(Bo && Bo->Gtt && Bo->Offset == RDRM_GTT_OFFSET && SysLive == 4 && Flushes == Flushed + 1);
    Mdl = Bo->Backing;
    for (i = 0; i < 3; ++i)
    {
        CHECK(Pte[i] == (((ULONGLONG)Mdl->Pfn[i] << 12) | 0x67));
        ((ULONG *)SysPage((ULONGLONG)Mdl->Pfn[i] << 12))[5] = 0xabc0 + i;
        CHECK(*GpuMemory(Gtt + 4096 * i + 20) == 0xabc0 + i);
    }
    CHECK(Pte[3] == (Dummy | 2) && Mdl->Pfn[1] != Mdl->Pfn[0] + 1);
    CHECK(Ioctl(Drm, RDRM_CMD_INFO, &Info, sizeof(Info), &Result) == 0 && Info.Value == 3 * 4096);
    /* Mapped cached into the caller. */
    memset(&M, 0, sizeof(M));
    M.Handle = C.Handle;
    UserMapFails = 1;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) < 0 && !UserMaps);
    UserMapFails = 0;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) == 0 && UserMaps == 1 && !Maps);
    CHECK(M.Address == 0x100000000000ull + (7ull << 32) + ((ULONGLONG)Mdl->Id << 20) && M.Size == 3 * 4096);
    /* PRESENT gets the GTT address. */
    {
        u32 Request[(sizeof(RDRM_PRESENT) + sizeof(RDRM_RECT)) / 4];
        RDRM_PRESENT *P = (RDRM_PRESENT *)Request;
        RDRM_RECT R = {0, 0, 16, 16};
        memset(P, 0, sizeof(*P));
        P->Handle = C.Handle;
        P->Pitch = 256;
        P->Width = 16;
        P->Height = 16;
        P->Count = 1;
        memcpy(P + 1, &R, sizeof(R));
        Drm->Setup.Present = TestPresent;
        PresentReturns = 0;
        CHECK(Ioctl(Drm, RDRM_CMD_PRESENT, Request, sizeof(Request), &Result) == 0 && PresentSource == Gtt);
    }
    /* Close: unmapped in the caller, entries back to the dummy page, the
     * pages freed. */
    memset(&A, 0, sizeof(A));
    A.Handle = C.Handle;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CLOSE, &A, sizeof(A), &Result) == 0);
    CHECK(UserUnmaps == 1 && UserMapPid == 7 && SysLive == 1 && !Drm->Device.GttUsed);
    for (i = 0; i < 3; ++i)
        CHECK(Pte[i] == (Dummy | 2));
    /* No pages, or too few: refused, nothing entered. */
    MdlFails = 2; /* the first try and the one after reaping */
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == -RDRM_ENOMEM);
    MdlShort = 1;
    MdlFails = 0;
    C.Size = 2 * 4096;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == 0 && SysLive == 3);
    CHECK(!MdlShort && Pte[0] != (Dummy | 2));
    /* VRAM buffers still go to VRAM, mapped through the BAR. */
    C.Size = 4096;
    C.InitialDomain = RADEON_GEM_DOMAIN_VRAM | RADEON_GEM_DOMAIN_GTT;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_CREATE, &C, sizeof(C), &Result) == 0);
    memset(&M, 0, sizeof(M));
    M.Handle = C.Handle;
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) == 0 && Maps == 1);
    CHECK(M.Address == USER_BASE + (7ull << 32) + TableOff + RADEON_GART_VRAM_BYTES);
    /* The owner exits: both freed, the GTT one unmapped in the owner. */
    memset(&M, 0, sizeof(M));
    M.Handle = Drm->Device.Bos->Next->Handle;
    CHECK(Drm->Device.Bos->Next->Gtt);
    CHECK(Ioctl(Drm, RDRM_CMD_GEM_MMAP, &M, sizeof(M), &Result) == 0 && UserMaps == 2);
    Notify(NULL, (HANDLE)(uintptr_t)7, 0);
    CHECK(UserUnmaps == 2 && Unmaps == 1 && SysLive == 1 && !Drm->Device.Count);
    for (i = 0; i < 2; ++i)
        CHECK(Pte[i] == (Dummy | 2));

    /* Taken down, the VM registers are as before. */
    RadeonDrmGartStop(Drm);
    CHECK(Regs[0x2064 / 4] == 0x500 && Regs[0x1400 / 4] == 0x0605ce02 && !Regs[0x1410 / 4] &&
          !Regs[0x2034 / 4] && !SysLive && Freed == 1);
    RadeonDrmInstance = NULL;
    free(Drm);
    puts("radeon_drm: GART up as cayman_pcie_gart_enable, self-test through the table, GTT buffers "
         "in system pages, every failure undone");
}

int
main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    Vram = calloc(1, VRAM_BYTES);
    SysRam = calloc(SYS_PAGES, 4096);
    CHECK(Vram && SysRam);
    CreateTests();
    IoctlTests();
    GartTests();
    puts("radeon_drm: PASS");
    return 0;
}
