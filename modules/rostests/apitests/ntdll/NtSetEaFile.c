/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for NtSetEaFile and NtQueryEaFile on every file system
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

/* FILE_GET_EA_INFORMATION, which only the headers for drivers have */
typedef struct _EA_NAME_ENTRY
{
    ULONG NextEntryOffset;
    UCHAR EaNameLength;
    CHAR EaName[1];
} EA_NAME_ENTRY, *PEA_NAME_ENTRY;

#define EA_BUFFER   65536
#define NAMES       12

static UCHAR In[EA_BUFFER], Out[EA_BUFFER];
static ULONG InUsed, InLast;

static VOID Begin(VOID)
{
    memset(In, 0, sizeof(In));
    InUsed = InLast = 0;
}

static VOID Add(PCSTR Name, const void *Value, USHORT Length)
{
    PFILE_FULL_EA_INFORMATION Ea;
    ULONG Start = (InUsed + 3) & ~3;

    if (InUsed)
        ((PFILE_FULL_EA_INFORMATION)(In + InLast))->NextEntryOffset = Start - InLast;
    Ea = (PFILE_FULL_EA_INFORMATION)(In + Start);
    Ea->EaNameLength = (UCHAR)strlen(Name);
    Ea->EaValueLength = Length;
    strcpy(Ea->EaName, Name);
    if (Length)
        memcpy(Ea->EaName + Ea->EaNameLength + 1, Value, Length);
    InLast = Start;
    InUsed = Start + FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) + Ea->EaNameLength + 1 + Length;
}

static NTSTATUS Set(HANDLE File)
{
    IO_STATUS_BLOCK Io;
    return NtSetEaFile(File, &Io, In, InUsed);
}

static NTSTATUS Query(HANDLE File, ULONG Length, BOOLEAN Single, PVOID List, ULONG ListLength,
                      PULONG Index, BOOLEAN Restart, PULONG_PTR Info)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    memset(Out, 0xCC, sizeof(Out));
    Io.Information = 0;
    Status = NtQueryEaFile(File, &Io, Out, Length, Single, List, ListLength, Index, Restart);
    if (Info)
        *Info = Io.Information;
    return Status;
}

static ULONG Count(VOID)
{
    PFILE_FULL_EA_INFORMATION Ea = (PVOID)Out;
    ULONG n;

    for (n = 1; Ea->NextEntryOffset != 0 && n < 1000; n++)
        Ea = (PVOID)((PUCHAR)Ea + Ea->NextEntryOffset);
    return n;
}

static PFILE_FULL_EA_INFORMATION Find(PCSTR Name)
{
    PFILE_FULL_EA_INFORMATION Ea = (PVOID)Out;
    ULONG n;

    for (n = 0; n < 1000; n++)
    {
        /* Some file systems return the names in upper case */
        if (Ea->EaNameLength == strlen(Name) && !_strnicmp(Ea->EaName, Name, Ea->EaNameLength))
            return Ea;
        if (!Ea->NextEntryOffset)
            break;
        Ea = (PVOID)((PUCHAR)Ea + Ea->NextEntryOffset);
    }
    return NULL;
}

static BOOL Has(PCSTR Name, const void *Value, USHORT Length)
{
    PFILE_FULL_EA_INFORMATION Ea = Find(Name);

    return Ea && Ea->EaValueLength == Length && !memcmp(Ea->EaName + Ea->EaNameLength + 1, Value, Length);
}

static ULONG EaSize(HANDLE File)
{
    FILE_EA_INFORMATION Info = { 0xFFFFFFFF };
    IO_STATUS_BLOCK Io;
    NTSTATUS Status = NtQueryInformationFile(File, &Io, &Info, sizeof(Info), FileEaInformation);

    ok(Status == STATUS_SUCCESS, "FileEaInformation: 0x%lx\n", Status);
    return Info.EaSize;
}

static ULONG AddName(PUCHAR List, ULONG Offset, PCSTR Name, BOOL Last)
{
    PEA_NAME_ENTRY Get = (PVOID)(List + Offset);
    ULONG Size = (FIELD_OFFSET(EA_NAME_ENTRY, EaName) + (ULONG)strlen(Name) + 1 + 3) & ~3;

    Get->NextEntryOffset = Last ? 0 : Size;
    Get->EaNameLength = (UCHAR)strlen(Name);
    strcpy(Get->EaName, Name);
    return Offset + Size;
}

static HANDLE Open(PCSTR Path, DWORD Disposition)
{
    return CreateFileA(Path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, Disposition, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static VOID TestBasics(PCSTR Path, PCSTR Fs)
{
    UCHAR Big[700], List[128];
    PFILE_FULL_EA_INFORMATION Ea;
    ULONG_PTR Info;
    NTSTATUS Status;
    HANDLE File;
    ULONG Size, Full, Index, n;

    for (n = 0; n < sizeof(Big); n++)
        Big[n] = (UCHAR)(n * 7 + 1);

    File = Open(Path, OPEN_EXISTING);
    ok(File != INVALID_HANDLE_VALUE, "%s: error %lu\n", Fs, GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_NO_EAS_ON_FILE, "%s: no EAs: 0x%lx\n", Fs, Status);
    ok(EaSize(File) == 0, "%s: EA size without EAs\n", Fs);

    Begin();
    Add("First", "value1", 6);
    Add("Second", Big, 300);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: two EAs: 0x%lx\n", Fs, Status);
    /* The packed size, with or without the 4 bytes for the length of the list */
    Size = EaSize(File);
    ok(Size == 5 + 5 + 6 + 5 + 6 + 300 || Size == 4 + 5 + 5 + 6 + 5 + 6 + 300, "%s: EA size %lu\n", Fs, Size);

    /* One more must not touch the others */
    Begin();
    Add("Third", "3", 1);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: third EA: 0x%lx\n", Fs, Status);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, &Info);
    ok(Status == STATUS_SUCCESS, "%s: query: 0x%lx\n", Fs, Status);
    if (Status == STATUS_SUCCESS)
    {
        ok(Count() == 3, "%s: %lu EAs instead of 3\n", Fs, Count());
        ok(Has("First", "value1", 6) && Has("Second", Big, 300) && Has("Third", "3", 1), "%s: EAs lost or wrong\n", Fs);
    }

    /* Smaller, larger and deleted; the case of the names does not matter */
    Begin();
    Add("SECOND", "short", 5);
    Add("third", Big, 500);
    Add("first", NULL, 0);
    Add("NotThere", NULL, 0);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: changes: 0x%lx\n", Fs, Status);
    CloseHandle(File);

    File = Open(Path, OPEN_EXISTING);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, &Info);
    ok(Status == STATUS_SUCCESS, "%s: query: 0x%lx\n", Fs, Status);
    Full = (ULONG)Info;
    if (Status == STATUS_SUCCESS)
    {
        ok(Count() == 2, "%s: %lu EAs instead of 2\n", Fs, Count());
        ok(Has("Second", "short", 5) && Has("Third", Big, 500), "%s: changed EAs wrong\n", Fs);
        ok(Out[Full] == 0xCC, "%s: written behind %lu bytes\n", Fs, Full);
    }

    /* By name, in this order, and a dummy for the one that is not there */
    memset(List, 0, sizeof(List));
    Size = AddName(List, 0, "third", FALSE);
    Size = AddName(List, Size, "missing", FALSE);
    Size = AddName(List, Size, "second", TRUE);
    Status = Query(File, sizeof(Out), FALSE, List, Size, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS, "%s: by name: 0x%lx\n", Fs, Status);
    if (Status == STATUS_SUCCESS)
    {
        Ea = (PVOID)Out;
        ok(Count() == 3, "%s: %lu entries instead of 3\n", Fs, Count());
        ok(!_strnicmp(Ea->EaName, "third", 5), "%s: wrong order\n", Fs);
        ok(Has("third", Big, 500) && Has("missing", "", 0) && Has("second", "short", 5), "%s: by name wrong\n", Fs);
    }

    /* One at a time */
    for (n = 0; n < 4; n++)
    {
        Status = Query(File, sizeof(Out), TRUE, NULL, 0, NULL, n == 0, NULL);
        if (!NT_SUCCESS(Status))
            break;
        ok(Count() == 1, "%s: %lu instead of one\n", Fs, Count());
    }
    ok(n == 2 && Status == STATUS_NO_MORE_EAS, "%s: %lu EAs, then 0x%lx\n", Fs, n, Status);

    /* By number */
    Index = 2;
    Status = Query(File, sizeof(Out), TRUE, NULL, 0, &Index, FALSE, NULL);
    ok(Status == STATUS_SUCCESS, "%s: number 2: 0x%lx\n", Fs, Status);
    Index = 50;
    Status = Query(File, sizeof(Out), TRUE, NULL, 0, &Index, FALSE, NULL);
    ok(Status == STATUS_NONEXISTENT_EA_ENTRY, "%s: number 50: 0x%lx\n", Fs, Status);

    /* No room for the last one: the next call continues there */
    Status = Query(File, Full - 1, FALSE, NULL, 0, NULL, TRUE, &Info);
    ok(Status == STATUS_BUFFER_OVERFLOW, "%s: small buffer: 0x%lx\n", Fs, Status);
    if (Status == STATUS_BUFFER_OVERFLOW)
    {
        ok(Count() == 1, "%s: %lu instead of one\n", Fs, Count());
        n = Find("second") ? 1 : 0;
        Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, FALSE, NULL);
        ok(Status == STATUS_SUCCESS, "%s: continued: 0x%lx\n", Fs, Status);
        if (Status == STATUS_SUCCESS)
            ok(Count() == 1 && Find(n ? "third" : "second") != NULL, "%s: an EA was left out\n", Fs);
    }
    Status = Query(File, 10, FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_BUFFER_TOO_SMALL, "%s: tiny buffer: 0x%lx\n", Fs, Status);

    /* A bad name: nothing of the list is used */
    Begin();
    Add("Good", "x", 1);
    Add("Ba*d", "x", 1);
    Status = Set(File);
    ok(Status == STATUS_INVALID_EA_NAME, "%s: bad name: 0x%lx\n", Fs, Status);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Count() == 2 && !Find("Good"), "%s: after the bad name: 0x%lx\n", Fs, Status);

    /* All gone */
    Begin();
    Add("Second", NULL, 0);
    Add("Third", NULL, 0);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: delete: 0x%lx\n", Fs, Status);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_NO_EAS_ON_FILE, "%s: all deleted: 0x%lx\n", Fs, Status);
    ok(EaSize(File) == 0, "%s: EA size after deleting\n", Fs);
    CloseHandle(File);
}

/* Random changes, compared with what should be there */
static VOID TestRandom(PCSTR Path, PCSTR Fs, ULONG Rounds)
{
    static UCHAR Values[NAMES][600], New[3][600];
    USHORT Lengths[NAMES] = { 0 };
    ULONG Seed = 2557, Round, n, i, Want, Which[3], Full = 0;
    USHORT NewLengths[3];
    CHAR Name[16];
    NTSTATUS Status;
    HANDLE File = Open(Path, OPEN_EXISTING);

    if (File == INVALID_HANDLE_VALUE)
        return;

    for (Round = 0; Round < Rounds; Round++)
    {
        Begin();
        n = 1 + RtlRandom(&Seed) % 3;
        for (i = 0; i < n; i++)
        {
            /* Different names in one list */
            Which[i] = (RtlRandom(&Seed) % (NAMES / 3)) * 3 + i;
            NewLengths[i] = (USHORT)((RtlRandom(&Seed) % 3) ? RtlRandom(&Seed) % ((Round % 2) ? 600 : 40) : 0);
            memset(New[i], (int)(RtlRandom(&Seed) | 1), sizeof(New[i]));
            sprintf(Name, "Name%lu", Which[i]);
            Add(Name, New[i], NewLengths[i]);
        }
        Status = Set(File);
        if (Status == STATUS_SUCCESS)
        {
            for (i = 0; i < n; i++)
            {
                memcpy(Values[Which[i]], New[i], sizeof(New[i]));
                Lengths[Which[i]] = NewLengths[i];
            }
        }
        else if (Status == STATUS_EA_TOO_LARGE)
        {
            /* Nothing of the list may have been used */
            Full++;
        }
        else
        {
            ok(0, "%s, round %lu: 0x%lx\n", Fs, Round, Status);
            break;
        }

        for (Want = i = 0; i < NAMES; i++)
            Want += Lengths[i] != 0;
        Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
        if (Want == 0 ? Status != STATUS_NO_EAS_ON_FILE : (Status != STATUS_SUCCESS || Count() != Want))
        {
            ok(0, "%s, round %lu: 0x%lx, %lu EAs instead of %lu\n", Fs, Round, Status,
               NT_SUCCESS(Status) ? Count() : 0, Want);
            break;
        }
        for (i = 0; i < NAMES; i++)
        {
            sprintf(Name, "Name%lu", i);
            if (Lengths[i] && !Has(Name, Values[i], Lengths[i]))
                break;
        }
        if (i < NAMES)
        {
            ok(0, "%s, round %lu: %s is wrong\n", Fs, Round, Name);
            break;
        }
    }
    ok(Round == Rounds, "%s: stopped in round %lu\n", Fs, Round);
    trace("%s: %lu rounds, no room in %lu of them\n", Fs, Round, Full);
    CloseHandle(File);
}

/* Disks made for this test have files with attributes from Linux */
static VOID TestFixtures(PCSTR Root, PCSTR Fs)
{
    CHAR Path[MAX_PATH];
    NTSTATUS Status;
    HANDLE File, File2;
    UCHAR Value[200];
    DWORD Written;

    /* Two files that share one block of attributes */
    sprintf(Path, "%sea_share1.txt", Root);
    File = Open(Path, OPEN_EXISTING);
    if (File == INVALID_HANDLE_VALUE)
        return;
    sprintf(Path, "%sea_share2.txt", Root);
    File2 = Open(Path, OPEN_EXISTING);
    memset(Value, 'L', sizeof(Value));
    Status = Query(File2, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Has("linux", Value, 200), "%s: shared EA: 0x%lx\n", Fs, Status);
    Begin();
    Add("linux", "changed", 7);
    Add("more", Value, 190);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: change of a shared EA: 0x%lx\n", Fs, Status);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Count() == 2 && Has("linux", "changed", 7), "%s: changed file: 0x%lx\n", Fs, Status);
    Status = Query(File2, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Count() == 1 && Has("linux", Value, 200),
       "%s: the EAs of the other file changed: 0x%lx\n", Fs, Status);
    CloseHandle(File);
    CloseHandle(File2);

    /* This one also has a security label: not visible, and it must stay (checked with Linux tools) */
    sprintf(Path, "%sea_label.txt", Root);
    File = Open(Path, OPEN_EXISTING);
    ok(File != INVALID_HANDLE_VALUE, "%s: no ea_label.txt\n", Fs);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Count() == 1 && Has("small", "abc", 3), "%s: labelled file: 0x%lx, %lu EAs\n",
       Fs, Status, NT_SUCCESS(Status) ? Count() : 0);
    SetFilePointer(File, 0, NULL, FILE_END);
    ok(WriteFile(File, "more", 4, &Written, NULL), "%s: error %lu\n", Fs, GetLastError());
    Begin();
    Add("added", "def", 3);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: labelled file: 0x%lx\n", Fs, Status);
    CloseHandle(File);

    /* And this one is only written to */
    sprintf(Path, "%sea_keep.txt", Root);
    File = Open(Path, OPEN_EXISTING);
    SetFilePointer(File, 0, NULL, FILE_END);
    ok(WriteFile(File, "more", 4, &Written, NULL), "%s: error %lu\n", Fs, GetLastError());
    CloseHandle(File);
    File = Open(Path, OPEN_EXISTING);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS && Has("small", "abc", 3), "%s: after a write: 0x%lx\n", Fs, Status);
    CloseHandle(File);
}

static VOID TestVolume(PCSTR Root)
{
    CHAR Fs[40], FsName[16] = "", Dir[MAX_PATH], Path[MAX_PATH], Volume[16];
    UCHAR Value[900];
    NTSTATUS Status;
    HANDLE File;
    BOOL Ret;
    ULONG i;

    if (!GetVolumeInformationA(Root, NULL, 0, NULL, NULL, NULL, FsName, sizeof(FsName)))
        return;
    sprintf(Fs, "%s on %s", FsName, Root);
    sprintf(Dir, "%sea_test.tmp", Root);
    sprintf(Path, "%s\\file.txt", Dir);
    if (!CreateDirectoryA(Dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
    {
        trace("%s: not writable\n", Fs);
        return;
    }

    File = Open(Path, CREATE_ALWAYS);
    ok(File != INVALID_HANDLE_VALUE, "%s: error %lu\n", Fs, GetLastError());
    Begin();
    Add("Probe", NULL, 0);
    Status = Set(File);
    CloseHandle(File);
    if (Status == STATUS_EAS_NOT_SUPPORTED || Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_IMPLEMENTED)
    {
        trace("%s: no EAs (0x%lx)\n", Fs, Status);
        DeleteFileA(Path);
        RemoveDirectoryA(Dir);
        return;
    }
    trace("Testing %s\n", Fs);

    TestBasics(Path, Fs);
    TestBasics(Dir, Fs);
    TestRandom(Path, Fs, 300);

    /* Overwriting the file deletes its EAs */
    File = Open(Path, CREATE_ALWAYS);
    Begin();
    Add("Old", "1", 1);
    Status = Set(File);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    CloseHandle(File);
    File = Open(Path, OPEN_EXISTING);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
    CloseHandle(File);
    File = Open(Path, CREATE_ALWAYS);
    Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
    ok(Status == STATUS_NO_EAS_ON_FILE, "%s: overwritten file: 0x%lx\n", Fs, Status);
    CloseHandle(File);

    /* The next file with this place on the disk must start without EAs */
    memset(Value, 'x', sizeof(Value));
    for (i = 0; i < 20; i++)
    {
        File = Open(Path, CREATE_ALWAYS);
        Begin();
        Add("Old", "1", 1);
        Add("Large", Value, sizeof(Value));
        Status = Set(File);
        ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Fs, Status);
        CloseHandle(File);
        ok(DeleteFileA(Path), "%s: error %lu\n", Fs, GetLastError());
        File = Open(Path, CREATE_NEW);
        Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
        ok(Status == STATUS_NO_EAS_ON_FILE, "%s: new file: 0x%lx\n", Fs, Status);
        CloseHandle(File);
    }
    DeleteFileA(Path);
    RemoveDirectoryA(Dir);

    TestFixtures(Root, Fs);

    /* A volume has no EAs, and it must survive the question */
    sprintf(Volume, "\\\\.\\%c:", Root[0]);
    File = CreateFileA(Volume, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    Ret = File != INVALID_HANDLE_VALUE;
    if (Ret)
    {
        Status = Query(File, sizeof(Out), FALSE, NULL, 0, NULL, TRUE, NULL);
        ok(!NT_SUCCESS(Status), "%s: EAs of the volume: 0x%lx\n", Fs, Status);
        Begin();
        Add("Volume", "x", 1);
        Status = Set(File);
        ok(!NT_SUCCESS(Status), "%s: EA for the volume: 0x%lx\n", Fs, Status);
        CloseHandle(File);
    }
}

START_TEST(NtSetEaFile)
{
    DWORD Drives = GetLogicalDrives();
    CHAR Root[] = "A:\\";
    UINT Type;

    for (; Root[0] <= 'Z'; Root[0]++)
    {
        if (!(Drives & (1 << (Root[0] - 'A'))))
            continue;
        Type = GetDriveTypeA(Root);
        if (Type == DRIVE_FIXED || Type == DRIVE_RAMDISK || (Type == DRIVE_REMOVABLE && Root[0] > 'B'))
            TestVolume(Root);
    }
}
