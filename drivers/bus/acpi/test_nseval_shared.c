/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host-only ACPICA test: a predefined method that returns a NAMED package
 * (the ASUS X550DP _BIF: `PBIF [9] = BIF9 (); Return (PBIF)`) must not let
 * the evaluation's predefined-name repair or the caller's copy touch the
 * namespace object, which other threads re-store into concurrently (#1810).
 *
 * Runs the in-tree ACPICA on a minimal pthread OSL. Build from this directory:
 *   cc -std=gnu11 -g -O1 -fsanitize=address,undefined \
 *      -fno-sanitize=alignment -pthread -w \
 *      -Iacpica/include test_nseval_shared.c \
 *      $(sed -n 's/^    \(acpica\/[^ )]*\.c\))\?$/\1/p' CMakeLists.txt) \
 *      -o "$TMPDIR/acpitest" && "$TMPDIR/acpitest"
 */
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include "acpi.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "test_nseval_shared.c:%d: FAIL: %s\n", __LINE__, #x); exit(1); } } while (0)

/* ---- minimal OSL ---------------------------------------------------- */

static ACPI_PHYSICAL_ADDRESS RootPointer;

ACPI_STATUS AcpiOsInitialize(void) { return AE_OK; }
ACPI_STATUS AcpiOsTerminate(void) { return AE_OK; }
ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void) { return RootPointer; }
ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *Init, ACPI_STRING *New) { *New = NULL; return AE_OK; }
ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *Existing, ACPI_TABLE_HEADER **New) { *New = NULL; return AE_OK; }
ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *Existing, ACPI_PHYSICAL_ADDRESS *New, UINT32 *Len) { *New = 0; return AE_OK; }

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *Out)
{
    pthread_mutex_t *M = malloc(sizeof(*M));
    if (!M) return AE_NO_MEMORY;
    pthread_mutex_init(M, NULL);
    *Out = M;
    return AE_OK;
}
void AcpiOsDeleteLock(ACPI_SPINLOCK L) { pthread_mutex_destroy(L); free(L); }
ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK L) { pthread_mutex_lock(L); return 0; }
void AcpiOsReleaseLock(ACPI_SPINLOCK L, ACPI_CPU_FLAGS F) { pthread_mutex_unlock(L); }

ACPI_STATUS AcpiOsCreateSemaphore(UINT32 Max, UINT32 Initial, ACPI_SEMAPHORE *Out)
{
    sem_t *S = malloc(sizeof(*S));
    if (!S) return AE_NO_MEMORY;
    sem_init(S, 0, Initial);
    *Out = S;
    return AE_OK;
}
ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE S) { sem_destroy(S); free(S); return AE_OK; }
ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE S, UINT32 Units, UINT16 Timeout)
{
    if (Timeout == ACPI_DO_NOT_WAIT)
        return sem_trywait(S) ? AE_TIME : AE_OK;
    if (Timeout == ACPI_WAIT_FOREVER)
    {
        while (sem_wait(S)) CHECK(errno == EINTR);
        return AE_OK;
    }
    struct timespec Ts;
    clock_gettime(CLOCK_REALTIME, &Ts);
    Ts.tv_sec += Timeout / 1000;
    Ts.tv_nsec += (Timeout % 1000) * 1000000L;
    if (Ts.tv_nsec >= 1000000000L) { Ts.tv_sec++; Ts.tv_nsec -= 1000000000L; }
    return sem_timedwait(S, &Ts) ? AE_TIME : AE_OK;
}
ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE S, UINT32 Units) { while (Units--) sem_post(S); return AE_OK; }

void *AcpiOsAllocate(ACPI_SIZE Size) { return malloc(Size); }
void AcpiOsFree(void *P) { free(P); }

/* No object cache: every freed ACPICA object goes back to ASan. */
ACPI_STATUS AcpiOsCreateCache(char *Name, UINT16 Size, UINT16 Depth, ACPI_CACHE_T **Out)
{
    *Out = (ACPI_CACHE_T *)(ACPI_SIZE)Size;
    return AE_OK;
}
ACPI_STATUS AcpiOsDeleteCache(ACPI_CACHE_T *C) { return AE_OK; }
ACPI_STATUS AcpiOsPurgeCache(ACPI_CACHE_T *C) { return AE_OK; }
void *AcpiOsAcquireObject(ACPI_CACHE_T *C) { return calloc(1, (ACPI_SIZE)C); }
ACPI_STATUS AcpiOsReleaseObject(ACPI_CACHE_T *C, void *P) { free(P); return AE_OK; }

void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) { return (void *)(ACPI_SIZE)Where; }
void AcpiOsUnmapMemory(void *Where, ACPI_SIZE Length) { }
ACPI_STATUS AcpiOsGetPhysicalAddress(void *Va, ACPI_PHYSICAL_ADDRESS *Pa) { *Pa = (ACPI_SIZE)Va; return AE_OK; }

ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 Irq, ACPI_OSD_HANDLER H, void *Ctx) { return AE_OK; }
ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 Irq, ACPI_OSD_HANDLER H) { return AE_OK; }

ACPI_THREAD_ID AcpiOsGetThreadId(void) { return (ACPI_THREAD_ID)pthread_self(); }
ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK F, void *Ctx) { F(Ctx); return AE_OK; }
void AcpiOsWaitEventsComplete(void) { }
void AcpiOsSleep(UINT64 Ms) { struct timespec Ts = { Ms / 1000, (Ms % 1000) * 1000000L }; nanosleep(&Ts, NULL); }
void AcpiOsStall(UINT32 Us) { }
UINT64 AcpiOsGetTimer(void)
{
    struct timespec Ts;
    clock_gettime(CLOCK_MONOTONIC, &Ts);
    return (UINT64)Ts.tv_sec * 10000000ULL + Ts.tv_nsec / 100;
}

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS A, UINT32 *V, UINT32 W) { *V = 0; return AE_OK; }
ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS A, UINT32 V, UINT32 W) { return AE_OK; }
ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS A, UINT64 *V, UINT32 W) { *V = 0; return AE_OK; }
ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS A, UINT64 V, UINT32 W) { return AE_OK; }
ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *Id, UINT32 R, UINT64 *V, UINT32 W) { *V = 0; return AE_OK; }
ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *Id, UINT32 R, UINT64 V, UINT32 W) { return AE_OK; }
ACPI_STATUS AcpiOsSignal(UINT32 F, void *Info) { return AE_OK; }
ACPI_STATUS AcpiOsEnterSleep(UINT8 S, UINT32 A, UINT32 B) { return AE_OK; }

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Fmt, ...)
{
    va_list Args;
    va_start(Args, Fmt);
    vfprintf(stderr, Fmt, Args);
    va_end(Args);
}
void AcpiOsVprintf(const char *Fmt, va_list Args) { vfprintf(stderr, Fmt, Args); }

/* ---- tables --------------------------------------------------------- */

static UINT8 Aml[256];
static UINT32 AmlLen;

static void Emit(const void *P, UINT32 N) { CHECK(AmlLen + N <= sizeof(Aml)); memcpy(Aml + AmlLen, P, N); AmlLen += N; }
static void Byte(UINT8 B) { Emit(&B, 1); }
static void Name(const char *Seg) { CHECK(strlen(Seg) == 4); Emit(Seg, 4); }

/* Patch a PkgLength placeholder of 2 bytes at Pos so it covers [Pos, AmlLen). */
static UINT32 PkgOpen(void) { UINT32 Pos = AmlLen; Byte(0); Byte(0); return Pos; }
static void PkgClose(UINT32 Pos)
{
    UINT32 Len = AmlLen - Pos;
    CHECK(Len < 0x1000);
    Aml[Pos] = 0x40 | (Len & 0x0F);
    Aml[Pos + 1] = (UINT8)(Len >> 4);
}

static void Checksum(ACPI_TABLE_HEADER *T)
{
    UINT8 Sum = 0;
    T->Checksum = 0;
    for (UINT32 i = 0; i < T->Length; i++) Sum += ((UINT8 *)T)[i];
    T->Checksum = (UINT8)-Sum;
}

static void Header(ACPI_TABLE_HEADER *T, const char *Sig, UINT32 Length, UINT8 Revision)
{
    memset(T, 0, sizeof(*T));
    memcpy(T->Signature, Sig, 4);
    T->Length = Length;
    T->Revision = Revision;
    memcpy(T->OemId, "ROSTST", 6);
    memcpy(T->OemTableId, "T1810   ", 8);
    T->OemRevision = 1;
}

/*
 * DefinitionBlock ("", "DSDT", 2, "ROSTST", "T1810", 1)
 * {
 *     Device (BAT0)
 *     {
 *         Name (PBIF, Package (13) { 0,0,0,0,0,0,0,0,0, "", "", "", "" })
 *         Method (_BIF, 0, Serialized)
 *         {
 *             PBIF [9] = Buffer (4) { 0x41, 0x42, 0x43, 0x00 }
 *             Return (PBIF)
 *         }
 *     }
 * }
 */
static ACPI_TABLE_HEADER *BuildDsdt(void)
{
    UINT32 Dev, Pkg, Mth, Buf;

    AmlLen = sizeof(ACPI_TABLE_HEADER);
    Byte(0x5B); Byte(0x82); Dev = PkgOpen(); Name("BAT0");          /* DeviceOp */
      Byte(0x08); Name("PBIF");                                       /* NameOp */
        Byte(0x12); Pkg = PkgOpen(); Byte(13);                        /* PackageOp */
          for (int i = 0; i < 9; i++) Byte(0x00);                     /* ZeroOp */
          for (int i = 0; i < 4; i++) { Byte(0x0D); Byte(0x00); }     /* "" */
        PkgClose(Pkg);
      Byte(0x14); Mth = PkgOpen(); Name("_BIF"); Byte(0x08);          /* MethodOp, Serialized */
        Byte(0x70);                                                   /* StoreOp */
          Byte(0x11); Buf = PkgOpen(); Byte(0x0A); Byte(4);           /* BufferOp (4) */
            Byte('A'); Byte('B'); Byte('C'); Byte(0);
          PkgClose(Buf);
          Byte(0x88); Name("PBIF"); Byte(0x0A); Byte(9); Byte(0x00);  /* Index (PBIF, 9) */
        Byte(0xA4); Name("PBIF");                                     /* ReturnOp */
      PkgClose(Mth);
    PkgClose(Dev);

    ACPI_TABLE_HEADER *T = (ACPI_TABLE_HEADER *)Aml;
    UINT32 Len = AmlLen;
    Header(T, ACPI_SIG_DSDT, Len, 2);
    Checksum(T);
    return T;
}

static ACPI_TABLE_FADT Fadt;
static struct { ACPI_TABLE_HEADER Header; UINT64 Entry[1]; } __attribute__((packed)) Xsdt;
static ACPI_TABLE_RSDP Rsdp;

static void BuildTables(void)
{
    ACPI_TABLE_HEADER *Dsdt = BuildDsdt();

    Header(&Fadt.Header, ACPI_SIG_FADT, sizeof(Fadt), 6);
    Fadt.Flags = ACPI_FADT_HW_REDUCED;
    Fadt.XDsdt = (UINT64)(ACPI_SIZE)Dsdt;
    Checksum(&Fadt.Header);

    Header(&Xsdt.Header, ACPI_SIG_XSDT, sizeof(Xsdt), 1);
    Xsdt.Entry[0] = (UINT64)(ACPI_SIZE)&Fadt;
    Checksum(&Xsdt.Header);

    memcpy(Rsdp.Signature, ACPI_SIG_RSDP, 8);
    memcpy(Rsdp.OemId, "ROSTST", 6);
    Rsdp.Revision = 2;
    Rsdp.Length = sizeof(Rsdp);
    Rsdp.XsdtPhysicalAddress = (UINT64)(ACPI_SIZE)&Xsdt;
    UINT8 Sum = 0;
    for (UINT32 i = 0; i < ACPI_RSDP_CHECKSUM_LENGTH; i++) Sum += ((UINT8 *)&Rsdp)[i];
    Rsdp.Checksum = (UINT8)-Sum;
    Sum = 0;
    for (UINT32 i = 0; i < sizeof(Rsdp); i++) Sum += ((UINT8 *)&Rsdp)[i];
    Rsdp.ExtendedChecksum = (UINT8)-Sum;
    RootPointer = (ACPI_PHYSICAL_ADDRESS)(ACPI_SIZE)&Rsdp;
}

/* ---- tests ---------------------------------------------------------- */

static ACPI_OBJECT_TYPE Element9Type(const char *Path, ACPI_OBJECT **Out, ACPI_BUFFER *Buffer)
{
    Buffer->Length = ACPI_ALLOCATE_BUFFER;
    Buffer->Pointer = NULL;
    ACPI_STATUS Status = AcpiEvaluateObject(NULL, (ACPI_STRING)Path, NULL, Buffer);
    CHECK(ACPI_SUCCESS(Status));
    ACPI_OBJECT *Obj = Buffer->Pointer;
    CHECK(Obj->Type == ACPI_TYPE_PACKAGE && Obj->Package.Count == 13);
    *Out = &Obj->Package.Elements[9];
    return (*Out)->Type;
}

static volatile int Torn;

static void *Hammer(void *Arg)
{
    for (int i = 0; i < 20000; i++)
    {
        ACPI_BUFFER Buffer;
        ACPI_OBJECT *E;
        if (Element9Type("\\BAT0._BIF", &E, &Buffer) != ACPI_TYPE_STRING ||
            strcmp(E->String.Pointer, "ABC"))
        {
            __atomic_add_fetch(&Torn, 1, __ATOMIC_RELAXED);
        }
        AcpiOsFree(Buffer.Pointer);
    }
    return NULL;
}

int main(int argc, char **argv)
{
    ACPI_BUFFER Buffer;
    ACPI_OBJECT *E;

    BuildTables();
    CHECK(ACPI_SUCCESS(AcpiInitializeSubsystem()));
    CHECK(ACPI_SUCCESS(AcpiInitializeTables(NULL, 16, FALSE)));
    CHECK(ACPI_SUCCESS(AcpiLoadTables()));
    CHECK(ACPI_SUCCESS(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION)));
    CHECK(ACPI_SUCCESS(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION)));

    /* The caller gets the repaired value: _BIF element 9 must be a String */
    CHECK(Element9Type("\\BAT0._BIF", &E, &Buffer) == ACPI_TYPE_STRING);
    CHECK(!strcmp(E->String.Pointer, "ABC"));
    AcpiOsFree(Buffer.Pointer);

    /* ... but the repair must not have rewritten the namespace's PBIF */
    ACPI_OBJECT_TYPE T = Element9Type("\\BAT0.PBIF", &E, &Buffer);
    printf("after _BIF: caller got String, namespace PBIF[9] is %s\n",
        T == ACPI_TYPE_BUFFER ? "Buffer" : T == ACPI_TYPE_STRING ? "String" : "other");
    int Failed = !(T == ACPI_TYPE_BUFFER && E->Buffer.Length == 4 &&
        !memcmp(E->Buffer.Pointer, "ABC", 4));
    AcpiOsFree(Buffer.Pointer);
    printf("single-thread: %s\n", Failed ? "FAIL" : "PASS");

    /* Concurrent _BIF evaluations (the boot-41 shape): ASan flags the UAF */
    pthread_t Th[4];
    for (int i = 0; i < 4; i++) CHECK(!pthread_create(&Th[i], NULL, Hammer, NULL));
    for (int i = 0; i < 4; i++) pthread_join(Th[i], NULL);
    printf("concurrent _BIF x4: %d torn results: %s\n", Torn, Torn ? "FAIL" : "PASS");
    Failed |= !!Torn;

    CHECK(ACPI_SUCCESS(AcpiTerminate()));
    return Failed;
}
