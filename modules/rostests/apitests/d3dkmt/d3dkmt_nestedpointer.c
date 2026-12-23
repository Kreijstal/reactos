/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Pointers inside the structures of D3DKMT calls
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * badpointer passes a bad structure; here the structure is good and a pointer
 * in it is bad.  The kernel has to refuse an address in kernel space and
 * unmapped memory with an error, and must not touch the kernel address.
 *
 * Every pointer is first used with good memory, so that a refusal is known to
 * come from the pointer.  The kernel address is the unused end of the shared
 * user data page: user mode can read the same page at 0x7FFE0000, which shows
 * whether it was written.
 *
 * Needs an adapter that creates devices (softgpu in ReactOS).
 */

#include "precomp.h"
#include "../../../../drivers/directx/softgpu/softgpu_escape.h"

typedef NTSTATUS (APIENTRY *PFN_ANY)(PVOID);

#define UNUSED_OFFSET 0xC00
#define UNUSED_SIZE   0x400
#ifdef _WIN64
#define KERNEL_POINTER ((PVOID)(ULONG_PTR)(0xFFFFF78000000000ULL + UNUSED_OFFSET))
#else
#define KERNEL_POINTER ((PVOID)(ULONG_PTR)(0xFFDF0000 + UNUSED_OFFSET))
#endif
#define KERNEL_POINTER_MIRROR ((const UCHAR *)(ULONG_PTR)(0x7FFE0000 + UNUSED_OFFSET))

static UCHAR Canary[UNUSED_SIZE];
static PVOID Unmapped;
static PVOID BadPointer;
static PCSTR BadKind;
static D3DKMT_HANDLE hAdapter, hDevice;

static
VOID
CheckRefused(
    _In_ PCSTR What,
    _In_ NTSTATUS Status)
{
    ok(Status == STATUS_ACCESS_VIOLATION || Status == STATUS_INVALID_PARAMETER,
       "%s: %s pointer returned 0x%08lx\n", What, BadKind, Status);
    ok(!memcmp(KERNEL_POINTER_MIRROR, Canary, sizeof(Canary)),
       "%s: %s pointer: kernel memory was written\n", What, BadKind);
    memcpy(Canary, KERNEL_POINTER_MIRROR, sizeof(Canary));
}

/* Calls with *Field, a pointer in *Data, replaced by the bad one */
static
VOID
TestField(
    _In_ PCSTR What,
    _In_ PCSTR Call,
    _In_ PVOID Data,
    _In_ SIZE_T Size,
    _In_ PVOID Field)
{
    PFN_ANY pCall = (PFN_ANY)LoadD3DKMTProc(Call);
    SIZE_T Offset = (PUCHAR)Field - (PUCHAR)Data;
    ULONGLONG Copy[64];

    if (!pCall)
    {
        skip("%s is not exported\n", Call);
        return;
    }

    ok(Size <= sizeof(Copy), "%s: %Iu bytes\n", Call, Size);
    /* A call can change its structure */
    memcpy(Copy, Data, Size);
    *(PVOID *)((PUCHAR)Copy + Offset) = BadPointer;
    trace("%s, %s\n", What, BadKind);
    CheckRefused(What, pCall(Copy));
}

#define TEST_FIELD(Call, Data, Field) \
    TestField(Call " " #Field, Call, &(Data), sizeof(Data), (PVOID)&(Data).Field)

static
NTSTATUS
CallGood(
    _In_ PCSTR Call,
    _Inout_ PVOID Data)
{
    PFN_ANY pCall = (PFN_ANY)LoadD3DKMTProc(Call);

    return pCall ? pCall(Data) : STATUS_PROCEDURE_NOT_FOUND;
}

static
VOID
DestroyAllocations(
    _In_ D3DKMT_HANDLE hResource,
    _In_ const D3DKMT_HANDLE *Handles,
    _In_ UINT Count)
{
    D3DKMT_DESTROYALLOCATION Destroy;
    NTSTATUS Status;

    memset(&Destroy, 0, sizeof(Destroy));
    Destroy.hDevice = hDevice;
    Destroy.hResource = hResource;
    Destroy.phAllocationList = Count ? Handles : NULL;
    Destroy.AllocationCount = Count;
    Status = CallGood("D3DKMTDestroyAllocation", &Destroy);
    ok(Status == STATUS_SUCCESS, "D3DKMTDestroyAllocation returned 0x%08lx\n", Status);
}

static
VOID
TestQueryAdapterInfo(VOID)
{
    static const struct { KMTQUERYADAPTERINFOTYPE Type; PCSTR Name; UINT Size; } Types[] =
    {
        { KMTQAITYPE_GETSEGMENTSIZE,  "GETSEGMENTSIZE",  sizeof(D3DKMT_SEGMENTSIZEINFO) },
        { KMTQAITYPE_DRIVERVERSION,   "DRIVERVERSION",   sizeof(D3DKMT_DRIVERVERSION) },
        { KMTQAITYPE_ADAPTERTYPE,     "ADAPTERTYPE",     sizeof(D3DKMT_ADAPTERTYPE) },
        { KMTQAITYPE_UMDRIVERNAME,    "UMDRIVERNAME",    sizeof(D3DKMT_UMDFILENAMEINFO) },
        { KMTQAITYPE_UMOPENGLINFO,    "UMOPENGLINFO",    sizeof(D3DKMT_OPENGLINFO) },
        { KMTQAITYPE_UMDRIVERPRIVATE, "UMDRIVERPRIVATE", 64 },
    };
    D3DKMT_QUERYADAPTERINFO Query;
    ULONGLONG Buffer[128];
    CHAR What[64];
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < ARRAYSIZE(Types); i++)
    {
        memset(Buffer, 0, sizeof(Buffer));
        memset(&Query, 0, sizeof(Query));
        Query.hAdapter = hAdapter;
        Query.Type = Types[i].Type;
        Query.pPrivateDriverData = Buffer;
        Query.PrivateDriverDataSize = Types[i].Size;
        Status = CallGood("D3DKMTQueryAdapterInfo", &Query);
        sprintf(What, "D3DKMTQueryAdapterInfo(%s)", Types[i].Name);
        if (!NT_SUCCESS(Status))
        {
            /* The driver has no such information */
            skip("%s returned 0x%08lx\n", What, Status);
            continue;
        }
        TestField(What, "D3DKMTQueryAdapterInfo", &Query, sizeof(Query),
                  &Query.pPrivateDriverData);
    }
}

static
VOID
TestEscape(VOID)
{
    SOFTGPU_ESCAPE_SEGMENT_DATA Segment;
    D3DKMT_ESCAPE Escape;
    NTSTATUS Status;

    memset(&Segment, 0, sizeof(Segment));
    Segment.Code = SOFTGPU_ESCAPE_SEGMENT;
    memset(&Escape, 0, sizeof(Escape));
    Escape.hAdapter = hAdapter;
    Escape.hDevice = hDevice;
    Escape.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    Escape.pPrivateDriverData = &Segment;
    Escape.PrivateDriverDataSize = sizeof(Segment);
    Status = CallGood("D3DKMTEscape", &Escape);
    if (NT_SUCCESS(Status))
        ok(Segment.Size != 0, "The escape returned nothing\n");
    else
        skip("Not softgpu: D3DKMTEscape returned 0x%08lx\n", Status);
    TEST_FIELD("D3DKMTEscape", Escape, pPrivateDriverData);
}

static
VOID
TestEnumAdapters2(VOID)
{
    D3DKMT_ADAPTERINFO Adapters[16];
    D3DKMT_ENUMADAPTERS2 Enum;
    NTSTATUS Status;
    ULONG i;

    memset(&Enum, 0, sizeof(Enum));
    Status = CallGood("D3DKMTEnumAdapters2", &Enum);
    if (Status == STATUS_PROCEDURE_NOT_FOUND)
    {
        skip("D3DKMTEnumAdapters2 is not exported\n");
        return;
    }
    ok(Status == STATUS_SUCCESS, "Count: 0x%08lx\n", Status);
    ok(Enum.NumAdapters != 0, "No adapters\n");

    memset(Adapters, 0, sizeof(Adapters));
    Enum.NumAdapters = ARRAYSIZE(Adapters);
    Enum.pAdapters = Adapters;
    TEST_FIELD("D3DKMTEnumAdapters2", Enum, pAdapters);

    Status = CallGood("D3DKMTEnumAdapters2", &Enum);
    ok(Status == STATUS_SUCCESS, "D3DKMTEnumAdapters2 returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return;
    ok(Enum.NumAdapters != 0 && Enum.NumAdapters <= ARRAYSIZE(Adapters),
       "NumAdapters %lu\n", Enum.NumAdapters);
    for (i = 0; i < Enum.NumAdapters && i < ARRAYSIZE(Adapters); i++)
    {
        ok(Adapters[i].hAdapter != 0, "Adapter %lu has no handle\n", i);
        CloseAdapter(Adapters[i].hAdapter);
    }
}

static
VOID
TestAllocations(VOID)
{
    /* width, height, bits per pixel */
    UINT AllocationData[4] = { 64, 64, 32, 0 };
    UINT ResourceData[4] = { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };
    UINT RuntimeData[4] = { 0 };
    D3DKMT_ALLOCATIONRESIDENCYSTATUS Residency[2];
    D3DKMT_CREATESTANDARDALLOCATION Standard;
    D3DKMT_SETALLOCATIONPRIORITY Priority;
    D3DKMT_QUERYALLOCATIONRESIDENCY Query;
    D3DKMT_RECLAIMALLOCATIONS Reclaim;
    D3DKMT_DESTROYALLOCATION Destroy;
    D3DKMT_OFFERALLOCATIONS Offer;
    D3DDDI_ALLOCATIONINFO Info[2];
    D3DKMT_CREATEALLOCATION Create;
    D3DKMT_HANDLE Handles[2];
    UINT Priorities[2] = { 0x78000000, 0x78000000 }; /* D3DDDI_ALLOCATIONPRIORITY_NORMAL */
    D3DKMT_UNLOCK Unlock;
    D3DKMT_EVICT Evict;
    D3DKMT_LOCK Lock;
    NTSTATUS Status;
    ULONG i;

    memset(Info, 0, sizeof(Info));
    for (i = 0; i < ARRAYSIZE(Info); i++)
    {
        Info[i].pPrivateDriverData = AllocationData;
        Info[i].PrivateDriverDataSize = sizeof(AllocationData);
    }
    memset(&Create, 0, sizeof(Create));
    Create.hDevice = hDevice;
    Create.NumAllocations = ARRAYSIZE(Info);
    Create.pAllocationInfo = Info;
    Create.pPrivateDriverData = ResourceData;
    Create.PrivateDriverDataSize = sizeof(ResourceData);
    Create.pPrivateRuntimeData = RuntimeData;
    Create.PrivateRuntimeDataSize = sizeof(RuntimeData);

    TEST_FIELD("D3DKMTCreateAllocation", Create, pAllocationInfo);
    TEST_FIELD("D3DKMTCreateAllocation", Create, pPrivateDriverData);
    TEST_FIELD("D3DKMTCreateAllocation", Create, pPrivateRuntimeData);

    /* The second allocation is bad: the first must not be left behind */
    Info[0].hAllocation = Info[1].hAllocation = 0;
    {
        D3DKMT_CREATEALLOCATION Copy = Create;

        Info[1].pPrivateDriverData = BadPointer;
        trace("allocation private data, %s\n", BadKind);
        CheckRefused("D3DKMTCreateAllocation allocation private data",
                     CallGood("D3DKMTCreateAllocation", &Copy));
        ok(Info[0].hAllocation == 0, "A failed call returned a handle\n");
    }
    Info[1].pPrivateDriverData = AllocationData;

    memset(&Standard, 0, sizeof(Standard));
    {
        D3DKMT_CREATEALLOCATION Copy = Create;

        Copy.Flags.StandardAllocation = 1;
        Copy.pStandardAllocation = &Standard;
        Copy.PrivateDriverDataSize = 0;
        TEST_FIELD("D3DKMTCreateAllocation", Copy, pStandardAllocation);
    }

    Status = CallGood("D3DKMTCreateAllocation", &Create);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateAllocation returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
    {
        skip("No allocations\n");
        return;
    }
    Handles[0] = Info[0].hAllocation;
    Handles[1] = Info[1].hAllocation;
    ok(Handles[0] != 0 && Handles[1] != 0 && Handles[0] != Handles[1],
       "Handles 0x%x 0x%x\n", Handles[0], Handles[1]);
    ok(Info[0].pPrivateDriverData == AllocationData && Info[0].PrivateDriverDataSize == sizeof(AllocationData),
       "The description was changed\n");
    ok(Create.pAllocationInfo == Info && Create.pPrivateDriverData == ResourceData,
       "The pointers in the structure were changed\n");

    memset(&Query, 0, sizeof(Query));
    Query.hDevice = hDevice;
    Query.phAllocationList = Handles;
    Query.AllocationCount = ARRAYSIZE(Handles);
    Query.pResidencyStatus = Residency;
    memset(Residency, 0, sizeof(Residency));
    Status = CallGood("D3DKMTQueryAllocationResidency", &Query);
    ok(Status == STATUS_SUCCESS, "D3DKMTQueryAllocationResidency returned 0x%08lx\n", Status);
    ok(Residency[0] >= 1 && Residency[0] <= 3 && Residency[1] >= 1 && Residency[1] <= 3,
       "Residency %d %d\n", Residency[0], Residency[1]);
    TEST_FIELD("D3DKMTQueryAllocationResidency", Query, phAllocationList);
    TEST_FIELD("D3DKMTQueryAllocationResidency", Query, pResidencyStatus);

    memset(&Priority, 0, sizeof(Priority));
    Priority.hDevice = hDevice;
    Priority.phAllocationList = Handles;
    Priority.AllocationCount = ARRAYSIZE(Handles);
    Priority.pPriorities = Priorities;
    Status = CallGood("D3DKMTSetAllocationPriority", &Priority);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetAllocationPriority returned 0x%08lx\n", Status);
    TEST_FIELD("D3DKMTSetAllocationPriority", Priority, phAllocationList);

    memset(&Evict, 0, sizeof(Evict));
    Evict.hDevice = hDevice;
    Evict.NumAllocations = ARRAYSIZE(Handles);
    Evict.AllocationList = Handles;
    TEST_FIELD("D3DKMTEvict", Evict, AllocationList);

    memset(&Offer, 0, sizeof(Offer));
    Offer.hDevice = hDevice;
    Offer.HandleList = Handles;
    Offer.NumAllocations = ARRAYSIZE(Handles);
    Offer.Priority = D3DKMT_OFFER_PRIORITY_NORMAL;
    TEST_FIELD("D3DKMTOfferAllocations", Offer, HandleList);

    memset(&Reclaim, 0, sizeof(Reclaim));
    Reclaim.hDevice = hDevice;
    Reclaim.HandleList = Handles;
    Reclaim.NumAllocations = ARRAYSIZE(Handles);
    TEST_FIELD("D3DKMTReclaimAllocations", Reclaim, HandleList);

    memset(&Lock, 0, sizeof(Lock));
    Lock.hDevice = hDevice;
    Lock.hAllocation = Handles[0];
    Status = CallGood("D3DKMTLock", &Lock);
    ok(Status == STATUS_SUCCESS, "D3DKMTLock returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        memset(&Unlock, 0, sizeof(Unlock));
        Unlock.hDevice = hDevice;
        Unlock.NumAllocations = 1;
        Unlock.phAllocations = Handles;
        TEST_FIELD("D3DKMTUnlock", Unlock, phAllocations);
        /* The refused calls left the allocation locked */
        *(volatile UINT *)Lock.pData = 0x12345678;
        Status = CallGood("D3DKMTUnlock", &Unlock);
        ok(Status == STATUS_SUCCESS, "D3DKMTUnlock returned 0x%08lx\n", Status);
    }

    memset(&Destroy, 0, sizeof(Destroy));
    Destroy.hDevice = hDevice;
    Destroy.phAllocationList = Handles;
    Destroy.AllocationCount = ARRAYSIZE(Handles);
    TEST_FIELD("D3DKMTDestroyAllocation", Destroy, phAllocationList);
    DestroyAllocations(0, Handles, ARRAYSIZE(Handles));
}

static
VOID
TestOpenResource(VOID)
{
    UINT AllocationData[4] = { 64, 64, 32, 0 };
    UINT ResourceData[4] = { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };
    UINT AllocationOut[4], ResourceOut[4], RuntimeOut[4];
    D3DDDI_OPENALLOCATIONINFO OpenInfo;
    D3DDDI_ALLOCATIONINFO Info;
    D3DKMT_CREATEALLOCATION Create;
    D3DKMT_OPENRESOURCE Open;
    NTSTATUS Status;

    memset(&Info, 0, sizeof(Info));
    Info.pPrivateDriverData = AllocationData;
    Info.PrivateDriverDataSize = sizeof(AllocationData);
    memset(&Create, 0, sizeof(Create));
    Create.hDevice = hDevice;
    Create.NumAllocations = 1;
    Create.pAllocationInfo = &Info;
    Create.pPrivateDriverData = ResourceData;
    Create.PrivateDriverDataSize = sizeof(ResourceData);
    Create.Flags.CreateResource = 1;
    Create.Flags.CreateShared = 1;
    Status = CallGood("D3DKMTCreateAllocation", &Create);
    ok(Status == STATUS_SUCCESS, "Shared resource: 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
    {
        skip("No shared resource\n");
        return;
    }
    ok(Create.hResource != 0 && Create.hGlobalShare != 0, "Handles 0x%x 0x%x\n",
       Create.hResource, Create.hGlobalShare);

    memset(&OpenInfo, 0, sizeof(OpenInfo));
    memset(AllocationOut, 0, sizeof(AllocationOut));
    memset(ResourceOut, 0, sizeof(ResourceOut));
    memset(&Open, 0, sizeof(Open));
    Open.hDevice = hDevice;
    Open.hGlobalShare = Create.hGlobalShare;
    Open.NumAllocations = 1;
    Open.pOpenAllocationInfo = &OpenInfo;
    Open.pPrivateRuntimeData = RuntimeOut;
    Open.pResourcePrivateDriverData = ResourceOut;
    Open.ResourcePrivateDriverDataSize = sizeof(ResourceOut);
    Open.pTotalPrivateDriverDataBuffer = AllocationOut;
    Open.TotalPrivateDriverDataBufferSize = sizeof(AllocationOut);
    TEST_FIELD("D3DKMTOpenResource", Open, pOpenAllocationInfo);
    TEST_FIELD("D3DKMTOpenResource", Open, pResourcePrivateDriverData);
    TEST_FIELD("D3DKMTOpenResource", Open, pTotalPrivateDriverDataBuffer);

    Status = CallGood("D3DKMTOpenResource", &Open);
    ok(Status == STATUS_SUCCESS, "D3DKMTOpenResource returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(OpenInfo.hAllocation != 0, "No allocation handle\n");
        ok(OpenInfo.pPrivateDriverData == AllocationOut, "pPrivateDriverData %p, expected %p\n",
           OpenInfo.pPrivateDriverData, AllocationOut);
        ok(OpenInfo.PrivateDriverDataSize == sizeof(AllocationData), "PrivateDriverDataSize %u\n",
           OpenInfo.PrivateDriverDataSize);
        ok(!memcmp(AllocationOut, AllocationData, sizeof(AllocationData)), "Wrong allocation data\n");
        ok(!memcmp(ResourceOut, ResourceData, sizeof(ResourceData)), "Wrong resource data\n");
    }

    DestroyAllocations(Create.hResource, NULL, 0);
}

static
VOID
TestCreateContext(VOID)
{
    D3DKMT_DESTROYCONTEXT Destroy;
    D3DKMT_CREATECONTEXT Create;
    UINT Data[4] = { 0 };
    NTSTATUS Status;

    memset(&Create, 0, sizeof(Create));
    Create.hDevice = hDevice;
    Create.EngineAffinity = 1;
    Create.pPrivateDriverData = Data;
    Create.PrivateDriverDataSize = sizeof(Data);
    TEST_FIELD("D3DKMTCreateContext", Create, pPrivateDriverData);

    Status = CallGood("D3DKMTCreateContext", &Create);
    ok(Status == STATUS_SUCCESS, "D3DKMTCreateContext returned 0x%08lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Create.pCommandBuffer != NULL, "No command buffer\n");
        Destroy.hContext = Create.hContext;
        Status = CallGood("D3DKMTDestroyContext", &Destroy);
        ok(Status == STATUS_SUCCESS, "D3DKMTDestroyContext returned 0x%08lx\n", Status);
    }
}

static
VOID
TestSync(VOID)
{
    D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU Signal;
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU Wait;
    D3DKMT_HANDLE Object = 0x7FFFFFF0; /* no such object */
    UINT64 Value = 1;
    NTSTATUS Status;

    /* syncext does this with real objects */
    memset(&Signal, 0, sizeof(Signal));
    Signal.hDevice = hDevice;
    Signal.ObjectCount = 1;
    Signal.ObjectHandleArray = &Object;
    Signal.FenceValueArray = &Value;
    Status = CallGood("D3DKMTSignalSynchronizationObjectFromCpu", &Signal);
    ok(!NT_SUCCESS(Status) && Status != STATUS_ACCESS_VIOLATION, "Bad object: 0x%08lx\n", Status);
    TEST_FIELD("D3DKMTSignalSynchronizationObjectFromCpu", Signal, ObjectHandleArray);
    TEST_FIELD("D3DKMTSignalSynchronizationObjectFromCpu", Signal, FenceValueArray);

    memset(&Wait, 0, sizeof(Wait));
    Wait.hDevice = hDevice;
    Wait.ObjectCount = 1;
    Wait.ObjectHandleArray = &Object;
    Wait.FenceValueArray = &Value;
    TEST_FIELD("D3DKMTWaitForSynchronizationObjectFromCpu", Wait, ObjectHandleArray);
    TEST_FIELD("D3DKMTWaitForSynchronizationObjectFromCpu", Wait, FenceValueArray);
}

static
VOID
TestDisplay(VOID)
{
    D3DKMT_VIDPNSOURCEOWNER_TYPE Type = D3DKMT_VIDPNSOURCEOWNER_UNOWNED;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId = 0;
    D3DKMT_SETVIDPNSOURCEOWNER Owner;
    D3DKMT_GETDISPLAYMODELIST List;
    D3DKMT_DISPLAYMODE *Modes;
    NTSTATUS Status;

    memset(&List, 0, sizeof(List));
    List.hAdapter = hAdapter;
    Status = CallGood("D3DKMTGetDisplayModeList", &List);
    Modes = NULL;
    if (NT_SUCCESS(Status) && List.ModeCount != 0)
        Modes = calloc(List.ModeCount, sizeof(*Modes));
    if (Modes)
    {
        List.pModeList = Modes;
        TEST_FIELD("D3DKMTGetDisplayModeList", List, pModeList);
        Status = CallGood("D3DKMTGetDisplayModeList", &List);
        ok(Status == STATUS_SUCCESS, "D3DKMTGetDisplayModeList returned 0x%08lx\n", Status);
        ok(Modes[0].Width != 0 && Modes[0].Height != 0, "Mode %ux%u\n", Modes[0].Width, Modes[0].Height);
        free(Modes);
    }
    else
    {
        skip("No mode list: 0x%08lx, %u modes\n", Status, List.ModeCount);
    }

    memset(&Owner, 0, sizeof(Owner));
    Owner.hDevice = hDevice;
    Owner.pType = &Type;
    Owner.pVidPnSourceId = &SourceId;
    Owner.VidPnSourceCount = 1;
    Status = CallGood("D3DKMTSetVidPnSourceOwner", &Owner);
    ok(Status == STATUS_SUCCESS, "D3DKMTSetVidPnSourceOwner returned 0x%08lx\n", Status);
    TEST_FIELD("D3DKMTSetVidPnSourceOwner", Owner, pType);
    TEST_FIELD("D3DKMTSetVidPnSourceOwner", Owner, pVidPnSourceId);
}

static
VOID
TestPointer(
    _In_ PVOID Pointer,
    _In_ PCSTR Kind)
{
    BadPointer = Pointer;
    BadKind = Kind;

    TestQueryAdapterInfo();
    TestEnumAdapters2();
    TestAllocations();
    TestOpenResource();
    TestCreateContext();
    TestSync();
    TestDisplay();
    TestEscape();
}

START_TEST(nestedpointer)
{
    hAdapter = OpenRenderAdapter();
    if (hAdapter)
        hDevice = CreateTestDevice(hAdapter);
    if (!hDevice)
    {
        skip("No adapter that creates devices\n");
        CloseAdapter(hAdapter);
        return;
    }

    Unmapped = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS);
    ok(Unmapped != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    memcpy(Canary, KERNEL_POINTER_MIRROR, sizeof(Canary));

    TestPointer(KERNEL_POINTER, "kernel");
    if (Unmapped)
    {
        TestPointer(Unmapped, "unmapped");
        VirtualFree(Unmapped, 0, MEM_RELEASE);
    }

    DestroyTestDevice(hDevice);
    CloseAdapter(hAdapter);
}
