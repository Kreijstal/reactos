/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for the access checks that also write audit events
 */

#include "precomp.h"

#define RIGHT_ALLOWED   0x0001
#define RIGHT_OTHER     0x0002
#define RIGHT_DENIED    0x0004

NTSYSCALLAPI
NTSTATUS
NTAPI
NtAccessCheckByTypeResultListAndAuditAlarmByHandle(
    _In_ PUNICODE_STRING SubsystemName,
    _In_opt_ PVOID HandleId,
    _In_ HANDLE ClientToken,
    _In_ PUNICODE_STRING ObjectTypeName,
    _In_ PUNICODE_STRING ObjectName,
    _In_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _In_opt_ PSID PrincipalSelfSid,
    _In_ ACCESS_MASK DesiredAccess,
    _In_ AUDIT_EVENT_TYPE AuditType,
    _In_ ULONG Flags,
    _In_reads_opt_(ObjectTypeListLength) POBJECT_TYPE_LIST ObjectTypeList,
    _In_ ULONG ObjectTypeListLength,
    _In_ PGENERIC_MAPPING GenericMapping,
    _In_ BOOLEAN ObjectCreation,
    _Out_writes_(ObjectTypeListLength) PACCESS_MASK GrantedAccessList,
    _Out_writes_(ObjectTypeListLength) PNTSTATUS AccessStatusList,
    _Out_ PBOOLEAN GenerateOnClose);

NTSYSCALLAPI
NTSTATUS
NTAPI
NtAccessCheckByTypeAndAuditAlarm(
    _In_ PUNICODE_STRING SubsystemName,
    _In_opt_ PVOID HandleId,
    _In_ PUNICODE_STRING ObjectTypeName,
    _In_ PUNICODE_STRING ObjectName,
    _In_ PSECURITY_DESCRIPTOR SecurityDescriptor,
    _In_opt_ PSID PrincipalSelfSid,
    _In_ ACCESS_MASK DesiredAccess,
    _In_ AUDIT_EVENT_TYPE AuditType,
    _In_ ULONG Flags,
    _In_reads_opt_(ObjectTypeLength) POBJECT_TYPE_LIST ObjectTypeList,
    _In_ ULONG ObjectTypeLength,
    _In_ PGENERIC_MAPPING GenericMapping,
    _In_ BOOLEAN ObjectCreation,
    _Out_ PACCESS_MASK GrantedAccess,
    _Out_ PNTSTATUS AccessStatus,
    _Out_ PBOOLEAN GenerateOnClose);

typedef BOOL (WINAPI *PFN_ACCESS_CHECK_AND_AUDIT_ALARM_W)(
    LPCWSTR, LPVOID, LPWSTR, LPWSTR, PSECURITY_DESCRIPTOR, DWORD, PGENERIC_MAPPING, BOOL,
    LPDWORD, LPBOOL, LPBOOL);

static UNICODE_STRING Subsystem = RTL_CONSTANT_STRING(L"ntdll_apitest");
static UNICODE_STRING TypeName = RTL_CONSTANT_STRING(L"TestType");
static UNICODE_STRING ObjectName = RTL_CONSTANT_STRING(L"TestObject");
static GENERIC_MAPPING Mapping = { RIGHT_ALLOWED, RIGHT_OTHER, RIGHT_DENIED, 0x001F0007 };

static
HANDLE
GetImpersonationToken(
    _In_ SECURITY_IMPERSONATION_LEVEL Level)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    SECURITY_QUALITY_OF_SERVICE Sqos;
    HANDLE ProcessToken, Token = NULL;
    NTSTATUS Status;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &ProcessToken);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return NULL;

    Sqos.Length = sizeof(Sqos);
    Sqos.ImpersonationLevel = Level;
    Sqos.ContextTrackingMode = 0;
    Sqos.EffectiveOnly = FALSE;
    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    ObjectAttributes.SecurityQualityOfService = &Sqos;
    Status = NtDuplicateToken(ProcessToken, TOKEN_QUERY | TOKEN_IMPERSONATE, &ObjectAttributes,
                              FALSE, TokenImpersonation, &Token);
    ok_ntstatus(Status, STATUS_SUCCESS);
    NtClose(ProcessToken);
    return NT_SUCCESS(Status) ? Token : NULL;
}

static
NTSTATUS
Impersonate(
    _In_opt_ HANDLE Token)
{
    return NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &Token, sizeof(Token));
}

static
NTSTATUS
Check(
    _In_opt_ PSECURITY_DESCRIPTOR Sd,
    _In_ ACCESS_MASK DesiredAccess,
    _Out_ PACCESS_MASK GrantedAccess,
    _Out_ PNTSTATUS AccessStatus)
{
    BOOLEAN GenerateOnClose = 0x55;

    *GrantedAccess = 0x55555555;
    *AccessStatus = 0x55555555;
    return NtAccessCheckAndAuditAlarm(&Subsystem, NULL, &TypeName, &ObjectName, Sd, DesiredAccess,
                                      &Mapping, FALSE, GrantedAccess, AccessStatus, &GenerateOnClose);
}

static
void
TestAccess(
    _In_ PSECURITY_DESCRIPTOR Sd,
    _In_ HANDLE Token)
{
    static const struct
    {
        ACCESS_MASK Desired;
        NTSTATUS Status;
        ACCESS_MASK Granted;
    } Tests[] =
    {
        { RIGHT_ALLOWED,                STATUS_SUCCESS,       RIGHT_ALLOWED },
        { RIGHT_OTHER,                  STATUS_ACCESS_DENIED, 0 },
        { RIGHT_DENIED,                 STATUS_ACCESS_DENIED, 0 },
        { RIGHT_ALLOWED | RIGHT_OTHER,  STATUS_ACCESS_DENIED, 0 },
        { RIGHT_ALLOWED | RIGHT_DENIED, STATUS_ACCESS_DENIED, 0 },
        { WRITE_DAC,                    STATUS_ACCESS_DENIED, 0 },
        { MAXIMUM_ALLOWED,              STATUS_SUCCESS,       RIGHT_ALLOWED },
    };
    UCHAR Buffer[sizeof(PRIVILEGE_SET) + 7 * sizeof(LUID_AND_ATTRIBUTES)];
    ULONG Length, i;
    ACCESS_MASK Granted;
    NTSTATUS Status, AccessStatus;

    for (i = 0; i < _countof(Tests); i++)
    {
        Status = Check(Sd, Tests[i].Desired, &Granted, &AccessStatus);
        ok(Status == STATUS_SUCCESS, "%lu: got status %lx\n", i, Status);
        ok(AccessStatus == Tests[i].Status, "%lu: got access status %lx\n", i, AccessStatus);
        ok(Granted == Tests[i].Granted, "%lu: got access %lx\n", i, Granted);

        /* The check without audit events has the same result */
        Length = sizeof(Buffer);
        Granted = 0x55555555;
        Status = NtAccessCheck(Sd, Token, Tests[i].Desired, &Mapping, (PPRIVILEGE_SET)Buffer, &Length,
                               &Granted, &AccessStatus);
        ok(Status == STATUS_SUCCESS, "%lu: got status %lx\n", i, Status);
        ok(AccessStatus == Tests[i].Status, "%lu: got access status %lx\n", i, AccessStatus);
        ok(Granted == Tests[i].Granted, "%lu: got access %lx\n", i, Granted);
    }

    Status = Check(Sd, GENERIC_READ, &Granted, &AccessStatus);
    ok_ntstatus(Status, STATUS_GENERIC_NOT_MAPPED);
    Status = Check(NULL, RIGHT_ALLOWED, &Granted, &AccessStatus);
    ok(!NT_SUCCESS(Status), "Got status %lx\n", Status);
}

static
void
TestResultList(
    _In_ PSECURITY_DESCRIPTOR Sd,
    _In_ HANDLE Token)
{
    static GUID ObjectGuid = { 0x12345678, 1, 2, { 1, 2, 3, 4, 5, 6, 7, 8 } };
    static GUID ChildGuid = { 0x12345679, 1, 2, { 1, 2, 3, 4, 5, 6, 7, 8 } };
    static const struct
    {
        ACCESS_MASK Desired;
        NTSTATUS Status;
        ACCESS_MASK Granted;
    } Whole[] =
    {
        { RIGHT_ALLOWED,                STATUS_SUCCESS,       RIGHT_ALLOWED },
        { RIGHT_OTHER,                  STATUS_ACCESS_DENIED, 0 },
        { RIGHT_ALLOWED | RIGHT_DENIED, STATUS_ACCESS_DENIED, 0 },
        { MAXIMUM_ALLOWED,              STATUS_SUCCESS,       RIGHT_ALLOWED },
    };
    OBJECT_TYPE_LIST List[2];
    ACCESS_MASK Granted[2];
    NTSTATUS Status, AccessStatus[2];
    BOOLEAN GenerateOnClose;
    HANDLE Anonymous;
    ULONG i, j;

    List[0].Level = ACCESS_OBJECT_GUID;
    List[0].Sbz = 0;
    List[0].ObjectType = &ObjectGuid;
    List[1].Level = ACCESS_PROPERTY_SET_GUID;
    List[1].Sbz = 0;
    List[1].ObjectType = &ChildGuid;

    for (i = 0; i < 2; i++)
    {
        RtlFillMemory(Granted, sizeof(Granted), 0x55);
        RtlFillMemory(AccessStatus, sizeof(AccessStatus), 0x55);
        GenerateOnClose = 0x55;
        /* With 17 parameters no system call has more */
        Status = NtAccessCheckByTypeResultListAndAuditAlarmByHandle(
                     &Subsystem, NULL, Token, &TypeName, &ObjectName, Sd, NULL,
                     i ? RIGHT_OTHER : RIGHT_ALLOWED, AuditEventObjectAccess, 0, List, 2, &Mapping,
                     FALSE, Granted, AccessStatus, &GenerateOnClose);
        ok(Status == STATUS_SUCCESS, "%lu: got status %lx\n", i, Status);
        ok(GenerateOnClose == FALSE, "%lu: got %x\n", i, GenerateOnClose);
        for (j = 0; j < 2; j++)
        {
            ok(AccessStatus[j] == (i ? STATUS_ACCESS_DENIED : STATUS_SUCCESS),
               "%lu, %lu: got access status %lx\n", i, j, AccessStatus[j]);
            ok(Granted[j] == (i ? 0 : RIGHT_ALLOWED), "%lu, %lu: got access %lx\n", i, j, Granted[j]);
        }
    }

    /* The denied right is not part of the maximum, and the same goes for the
     * check of the list as a whole */
    Status = NtAccessCheckByTypeResultListAndAuditAlarmByHandle(
                 &Subsystem, NULL, Token, &TypeName, &ObjectName, Sd, NULL,
                 MAXIMUM_ALLOWED, AuditEventObjectAccess, 0, List, 2, &Mapping,
                 FALSE, Granted, AccessStatus, &GenerateOnClose);
    ok_ntstatus(Status, STATUS_SUCCESS);
    for (j = 0; j < 2; j++)
    {
        ok(AccessStatus[j] == STATUS_SUCCESS, "%lu: got access status %lx\n", j, AccessStatus[j]);
        ok(Granted[j] == RIGHT_ALLOWED, "%lu: got access %lx\n", j, Granted[j]);
    }

    for (i = 0; i < _countof(Whole); i++)
    {
        Status = NtAccessCheckByTypeAndAuditAlarm(
                     &Subsystem, NULL, &TypeName, &ObjectName, Sd, NULL,
                     Whole[i].Desired, AuditEventObjectAccess, 0, List, 2, &Mapping,
                     FALSE, Granted, AccessStatus, &GenerateOnClose);
        ok(Status == STATUS_SUCCESS, "%lu: got status %lx\n", i, Status);
        ok(AccessStatus[0] == Whole[i].Status, "%lu: got access status %lx\n", i, AccessStatus[0]);
        ok(Granted[0] == Whole[i].Granted, "%lu: got access %lx\n", i, Granted[0]);
    }

    Anonymous = GetImpersonationToken(SecurityAnonymous);
    if (Anonymous == NULL)
        return;
    Status = NtAccessCheckByTypeResultListAndAuditAlarmByHandle(
                 &Subsystem, NULL, Anonymous, &TypeName, &ObjectName, Sd, NULL,
                 RIGHT_ALLOWED, AuditEventObjectAccess, 0, List, 2, &Mapping,
                 FALSE, Granted, AccessStatus, &GenerateOnClose);
    ok_ntstatus(Status, STATUS_BAD_IMPERSONATION_LEVEL);
    NtClose(Anonymous);
}

static
void
TestAdvapi32(
    _In_ PSECURITY_DESCRIPTOR Sd)
{
    PFN_ACCESS_CHECK_AND_AUDIT_ALARM_W pAccessCheckAndAuditAlarmW;
    BOOL Ret, AccessStatus, GenerateOnClose;
    DWORD Granted;

    pAccessCheckAndAuditAlarmW = (PFN_ACCESS_CHECK_AND_AUDIT_ALARM_W)
        GetProcAddress(LoadLibraryW(L"advapi32.dll"), "AccessCheckAndAuditAlarmW");
    ok(pAccessCheckAndAuditAlarmW != NULL, "AccessCheckAndAuditAlarmW is missing\n");
    if (pAccessCheckAndAuditAlarmW == NULL)
        return;

    AccessStatus = 0x55;
    Ret = pAccessCheckAndAuditAlarmW(L"ntdll_apitest", NULL, L"TestType", L"TestObject", Sd,
                                     RIGHT_ALLOWED, &Mapping, FALSE, &Granted, &AccessStatus, &GenerateOnClose);
    ok(Ret == TRUE, "Got %d, error %lu\n", Ret, GetLastError());
    ok(AccessStatus == TRUE, "Got %d\n", AccessStatus);
    ok(Granted == RIGHT_ALLOWED, "Got %lx\n", Granted);

    /* A refusal is a result, not a failure */
    AccessStatus = 0x55;
    SetLastError(0xdeadbeef);
    Ret = pAccessCheckAndAuditAlarmW(L"ntdll_apitest", NULL, L"TestType", L"TestObject", Sd,
                                     RIGHT_OTHER, &Mapping, FALSE, &Granted, &AccessStatus, &GenerateOnClose);
    ok(Ret == TRUE, "Got %d\n", Ret);
    ok(GetLastError() == ERROR_ACCESS_DENIED, "Got error %lu\n", GetLastError());
    ok(AccessStatus == FALSE, "Got %d\n", AccessStatus);
    ok(Granted == 0, "Got %lx\n", Granted);
}

START_TEST(NtAccessCheckAndAuditAlarm)
{
    /* World, and an owner the test does not run as: S-1-5-32-546 (Guests) */
    static SID WorldSid = { SID_REVISION, 1, { SECURITY_WORLD_SID_AUTHORITY }, { SECURITY_WORLD_RID } };
    static struct { SID Sid; ULONG More; } Guests =
    {
        { SID_REVISION, 2, { SECURITY_NT_AUTHORITY }, { SECURITY_BUILTIN_DOMAIN_RID } }, DOMAIN_ALIAS_RID_GUESTS
    };
    SECURITY_DESCRIPTOR Sd;
    ULONG AclBuffer[64];
    PACL Dacl = (PACL)AclBuffer;
    ACCESS_MASK Granted;
    NTSTATUS Status, AccessStatus;
    BOOLEAN Old;
    HANDLE Token;

    ok_ntstatus(RtlCreateAcl(Dacl, sizeof(AclBuffer), ACL_REVISION), STATUS_SUCCESS);
    ok_ntstatus(RtlAddAccessDeniedAce(Dacl, ACL_REVISION, RIGHT_DENIED, &WorldSid), STATUS_SUCCESS);
    ok_ntstatus(RtlAddAccessAllowedAce(Dacl, ACL_REVISION, RIGHT_ALLOWED | RIGHT_DENIED, &WorldSid), STATUS_SUCCESS);
    ok_ntstatus(RtlCreateSecurityDescriptor(&Sd, SECURITY_DESCRIPTOR_REVISION), STATUS_SUCCESS);
    ok_ntstatus(RtlSetOwnerSecurityDescriptor(&Sd, &Guests.Sid, FALSE), STATUS_SUCCESS);
    ok_ntstatus(RtlSetGroupSecurityDescriptor(&Sd, &Guests.Sid, FALSE), STATUS_SUCCESS);
    ok_ntstatus(RtlSetDaclSecurityDescriptor(&Sd, TRUE, Dacl, FALSE), STATUS_SUCCESS);

    Status = Check(&Sd, RIGHT_ALLOWED, &Granted, &AccessStatus);
    ok_ntstatus(Status, STATUS_NO_IMPERSONATION_TOKEN);

    /* The privilege counts in the token of the process */
    Status = RtlAdjustPrivilege(SE_AUDIT_PRIVILEGE, TRUE, FALSE, &Old);
    if (!NT_SUCCESS(Status))
    {
        skip("No audit privilege, status %lx\n", Status);
        return;
    }

    Token = GetImpersonationToken(SecurityImpersonation);
    if (Token != NULL)
    {
        Status = Impersonate(Token);
        ok_ntstatus(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            TestAccess(&Sd, Token);
            TestResultList(&Sd, Token);
            TestAdvapi32(&Sd);
            Impersonate(NULL);
        }
        NtClose(Token);
    }

    RtlAdjustPrivilege(SE_AUDIT_PRIVILEGE, Old, FALSE, &Old);
}
