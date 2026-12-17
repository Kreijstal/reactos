/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the miniport glue of the KMS subset (radeon_drm.c): the
 * handover from the CP0 probe, the IB pool and heap placement, the IOCTL
 * and its lock, user mappings in the calling process and the cleanup when
 * a buffer owner exits. The ring runs on the CP model of test_drm.c.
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
static unsigned Maps, Unmaps, Bases, Freed;
static unsigned long long UnmapPid;
static PVOID UnmapAt;
static char KernelLog[4096];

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
    return BaseFails ? NULL : (char *)Vram + Offset;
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

int
main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    Vram = calloc(1, VRAM_BYTES);
    CHECK(Vram);
    CreateTests();
    IoctlTests();
    puts("radeon_drm: PASS");
    return 0;
}
