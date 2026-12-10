/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Kernel-Mode Test Suite pico provider interface test
 */

#include <kmt_test.h>

#define NDEBUG
#include <debug.h>

/*
 * PsPico* is the ReactOS pico provider interface lxcore.sys runs on. It is
 * not the Windows one (PsRegisterPicoProvider), so Windows exports none of it.
 * The test never registers a provider: there is only one, and it belongs to
 * lxcore.sys.
 */

/* sdk/include/reactos/pico.h, without the trap frame types */
typedef struct _PICO_PROVIDER_ROUTINES
{
    SIZE_T Size;
    PVOID SystemCallDispatch;
    PVOID DispatchException;
    PVOID ThreadStart;
    PVOID ThreadExit;
    PVOID ProcessExit;
} PICO_PROVIDER_ROUTINES;

NTKERNELAPI PUCHAR NTAPI PsGetProcessImageFileName(PEPROCESS Process);

typedef NTSTATUS (NTAPI *PFN_REGISTER)(const PICO_PROVIDER_ROUTINES *);
typedef NTSTATUS (NTAPI *PFN_CREATE_PROCESS)(BOOLEAN, PVOID, PHANDLE);
typedef NTSTATUS (NTAPI *PFN_TERMINATE_THREAD)(PETHREAD, NTSTATUS);
typedef PVOID (NTAPI *PFN_GET_PROCESS_CONTEXT)(PEPROCESS);
typedef PVOID (NTAPI *PFN_GET_THREAD_CONTEXT)(PETHREAD);
typedef VOID (NTAPI *PFN_SET_PROCESS_NAME)(PEPROCESS, PCSTR);

/* Never called: no table the test passes is accepted */
static VOID NTAPI DummyRoutine(VOID) {}

START_TEST(PsPico)
{
    PFN_REGISTER pPsPicoRegisterProvider;
    PFN_CREATE_PROCESS pPsPicoCreateProcess;
    PFN_TERMINATE_THREAD pPsPicoTerminateThread;
    PFN_GET_PROCESS_CONTEXT pPsPicoGetProcessContext;
    PFN_GET_THREAD_CONTEXT pPsPicoGetThreadContext;
    PFN_SET_PROCESS_NAME pPsPicoSetProcessName;
    PICO_PROVIDER_ROUTINES Routines;
    UCHAR Name[15]; /* EPROCESS.ImageFileName */
    PUCHAR ImageName;
    HANDLE Handle;
    NTSTATUS Status;

    pPsPicoRegisterProvider = KmtGetSystemRoutineAddress(L"PsPicoRegisterProvider");
    pPsPicoCreateProcess = KmtGetSystemRoutineAddress(L"PsPicoCreateProcess");
    pPsPicoTerminateThread = KmtGetSystemRoutineAddress(L"PsPicoTerminateThread");
    pPsPicoGetProcessContext = KmtGetSystemRoutineAddress(L"PsPicoGetProcessContext");
    pPsPicoGetThreadContext = KmtGetSystemRoutineAddress(L"PsPicoGetThreadContext");
    pPsPicoSetProcessName = KmtGetSystemRoutineAddress(L"PsPicoSetProcessName");

    if (!is_reactos())
    {
        ok(pPsPicoRegisterProvider == NULL, "PsPicoRegisterProvider is exported by Windows\n");
        return;
    }

    ok(pPsPicoRegisterProvider != NULL, "PsPicoRegisterProvider is not exported\n");
    ok(pPsPicoCreateProcess != NULL, "PsPicoCreateProcess is not exported\n");
    ok(pPsPicoTerminateThread != NULL, "PsPicoTerminateThread is not exported\n");
    ok(pPsPicoGetProcessContext != NULL, "PsPicoGetProcessContext is not exported\n");
    ok(pPsPicoGetThreadContext != NULL, "PsPicoGetThreadContext is not exported\n");
    ok(pPsPicoSetProcessName != NULL, "PsPicoSetProcessName is not exported\n");
    if (!pPsPicoRegisterProvider || !pPsPicoCreateProcess || !pPsPicoTerminateThread ||
        !pPsPicoGetProcessContext || !pPsPicoGetThreadContext || !pPsPicoSetProcessName)
    {
        return;
    }

    /* Malformed provider tables are rejected before anything registers */
    Status = pPsPicoRegisterProvider(NULL);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);

    RtlZeroMemory(&Routines, sizeof(Routines));
    Routines.Size = sizeof(Routines);
    Routines.SystemCallDispatch = (PVOID)DummyRoutine;
    Routines.DispatchException = (PVOID)DummyRoutine;
    Routines.ThreadStart = (PVOID)DummyRoutine;
    Routines.ThreadExit = (PVOID)DummyRoutine;
    Routines.ProcessExit = (PVOID)DummyRoutine;

    Routines.Size = sizeof(Routines) - 1;
    Status = pPsPicoRegisterProvider(&Routines);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
    Routines.Size = sizeof(Routines);

    Routines.ProcessExit = NULL;
    Status = pPsPicoRegisterProvider(&Routines);
    ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
    Routines.ProcessExit = (PVOID)DummyRoutine;

    /* Only a pico process can be cloned */
    Handle = (HANDLE)(ULONG_PTR)0x1234;
    Status = pPsPicoCreateProcess(TRUE, NULL, &Handle);
    ok(Status == STATUS_INVALID_PARAMETER || Status == STATUS_NOT_SUPPORTED,
       "PsPicoCreateProcess(TRUE) returned 0x%lx\n", Status);
    ok_eq_pointer(Handle, (HANDLE)(ULONG_PTR)0x1234);

    /* The test's own process and thread are not pico ones */
    ok_eq_pointer(pPsPicoGetProcessContext(PsGetCurrentProcess()), NULL);
    ok_eq_pointer(pPsPicoGetThreadContext(PsGetCurrentThread()), NULL);
    ok_eq_hex(pPsPicoTerminateThread(PsGetCurrentThread(), STATUS_UNSUCCESSFUL), STATUS_INVALID_PARAMETER);

    /* Renaming is for pico processes only */
    ImageName = PsGetProcessImageFileName(PsGetCurrentProcess());
    RtlCopyMemory(Name, ImageName, sizeof(Name));
    pPsPicoSetProcessName(PsGetCurrentProcess(), "kmtest-renamed");
    ok(RtlCompareMemory(Name, ImageName, sizeof(Name)) == sizeof(Name), "a non-pico process was renamed\n");
}
