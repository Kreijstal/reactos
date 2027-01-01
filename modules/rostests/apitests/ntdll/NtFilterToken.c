/*
 * PROJECT:         ReactOS API tests
 * LICENSE:         GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:         Tests for the NtFilterToken API
 * COPYRIGHT:       Copyright 2021 George Bișoc <george.bisoc@reactos.org>
 */

#include "precomp.h"

static
HANDLE
GetTokenProcess(VOID)
{
    BOOL Success;
    HANDLE Token;

    Success = OpenProcessToken(GetCurrentProcess(),
                               TOKEN_DUPLICATE | TOKEN_QUERY,
                               &Token);
    if (!Success)
    {
        skip("GetTokenProcess() has failed to get the process' token (error code: %lu)!\n", GetLastError());
        return NULL;
    }

    return Token;
}

static
PTOKEN_GROUPS
QueryGroups(
    _In_ HANDLE Token)
{
    NTSTATUS Status;
    PTOKEN_GROUPS Groups;
    ULONG Size = 0;

    NtQueryInformationToken(Token, TokenGroups, NULL, 0, &Size);
    Groups = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (Groups == NULL)
        return NULL;

    Status = NtQueryInformationToken(Token, TokenGroups, Groups, Size, &Size);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Groups);
        return NULL;
    }

    return Groups;
}

static
ULONG
GetGroupAttributes(
    _In_ HANDLE Token,
    _In_ PSID Sid)
{
    PTOKEN_GROUPS Groups = QueryGroups(Token);
    ULONG i, Attributes = 0xdeadbeef;

    if (Groups == NULL)
        return Attributes;

    for (i = 0; i < Groups->GroupCount; i++)
    {
        if (RtlEqualSid(Groups->Groups[i].Sid, Sid))
        {
            Attributes = Groups->Groups[i].Attributes;
            break;
        }
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, Groups);
    return Attributes;
}

static
BOOLEAN
IsMember(
    _In_ HANDLE Token,
    _In_ PSID Sid)
{
    BOOL Member = 2;

    ok(CheckTokenMembership(Token, Sid, &Member), "CheckTokenMembership failed: %lu\n", GetLastError());
    return Member != FALSE;
}

/* A disabled group only counts for entries that deny something */
static
VOID
Test_DisableGroups(VOID)
{
    static SID WorldSid = { SID_REVISION, 1, { SECURITY_WORLD_SID_AUTHORITY }, { SECURITY_WORLD_RID } };
    static SID AbsentSid = { SID_REVISION, 1, { SECURITY_NT_AUTHORITY }, { 0x1234567 } };
    SID_IDENTIFIER_AUTHORITY NtAuthority = { SECURITY_NT_AUTHORITY };
    PSID AdminsSid = NULL;
    TOKEN_GROUPS Groups, Previous;
    TOKEN_STATISTICS Before, After;
    SECURITY_QUALITY_OF_SERVICE Qos = { sizeof(Qos), SecurityImpersonation, SECURITY_STATIC_TRACKING, FALSE };
    OBJECT_ATTRIBUTES ObjectAttributes;
    BYTE OwnerBuffer[sizeof(TOKEN_OWNER) + SECURITY_MAX_SID_SIZE];
    PTOKEN_OWNER Owner = (PTOKEN_OWNER)OwnerBuffer;
    HANDLE Token, Impersonation, Filtered, Effective;
    ULONG Attributes, Size;
    BYTE RestrictedBuffer[sizeof(TOKEN_GROUPS) + SECURITY_MAX_SID_SIZE];
    NTSTATUS Status;

    RtlAllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                0, 0, 0, 0, 0, 0, &AdminsSid);

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &Token);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    ObjectAttributes.SecurityQualityOfService = &Qos;
    Status = NtDuplicateToken(Token,
                              TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_GROUPS,
                              &ObjectAttributes, FALSE, TokenImpersonation, &Impersonation);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Token);
        return;
    }

    ok(IsMember(Impersonation, &WorldSid), "Everyone is not in the token\n");

    /* A SID that is not in the token is ignored */
    Groups.GroupCount = 1;
    Groups.Groups[0].Sid = &AbsentSid;
    Groups.Groups[0].Attributes = 0;
    Status = NtFilterToken(Impersonation, 0, &Groups, NULL, NULL, &Filtered);
    ok_hex(Status, STATUS_SUCCESS);
    ok(IsMember(Filtered, &WorldSid), "Everyone is not in the token\n");
    ok_hex(GetGroupAttributes(Filtered, &AbsentSid), 0xdeadbeef);
    NtClose(Filtered);

    Groups.Groups[0].Sid = &WorldSid;
    Status = NtFilterToken(Impersonation, 0, &Groups, NULL, NULL, &Filtered);
    ok_hex(Status, STATUS_SUCCESS);
    ok(!IsMember(Filtered, &WorldSid), "Everyone is still enabled\n");
    ok(IsMember(Impersonation, &WorldSid), "The original token was changed\n");
    Attributes = GetGroupAttributes(Filtered, &WorldSid);
    ok_hex(Attributes, SE_GROUP_USE_FOR_DENY_ONLY);

    /* This is not what makes a restricted token */
    RtlFillMemory(RestrictedBuffer, sizeof(RestrictedBuffer), 0x55);
    Status = NtQueryInformationToken(Filtered, TokenRestrictedSids, RestrictedBuffer, sizeof(RestrictedBuffer), &Size);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(((PTOKEN_GROUPS)RestrictedBuffer)->GroupCount, 0);

    /* It can't be enabled again */
    Groups.Groups[0].Attributes = SE_GROUP_ENABLED;
    Status = NtAdjustGroupsToken(Filtered, FALSE, &Groups, 0, NULL, NULL);
    ok_hex(Status, STATUS_CANT_ENABLE_DENY_ONLY);
    Status = NtAdjustGroupsToken(Filtered, TRUE, NULL, 0, NULL, NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok_hex(GetGroupAttributes(Filtered, &WorldSid), SE_GROUP_USE_FOR_DENY_ONLY);
    ok(!IsMember(Filtered, &WorldSid), "Everyone is enabled again\n");

    /* A copy with only the effective groups must not forget what is denied */
    Qos.EffectiveOnly = TRUE;
    Status = NtDuplicateToken(Filtered, TOKEN_QUERY | TOKEN_IMPERSONATE, &ObjectAttributes,
                              TRUE, TokenImpersonation, &Effective);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok_hex(GetGroupAttributes(Effective, &WorldSid), SE_GROUP_USE_FOR_DENY_ONLY);
        NtClose(Effective);
    }
    NtClose(Filtered);

    /* A mandatory group can't be disabled, and nothing else is changed then */
    Attributes = GetGroupAttributes(Impersonation, &WorldSid);
    ok(Attributes & SE_GROUP_MANDATORY, "Everyone has the attributes 0x%lx\n", Attributes);
    Groups.Groups[0].Attributes = 0;
    Status = NtQueryInformationToken(Impersonation, TokenStatistics, &Before, sizeof(Before), &Size);
    ok_hex(Status, STATUS_SUCCESS);
    Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, 0, NULL, NULL);
    ok_hex(Status, STATUS_CANT_DISABLE_MANDATORY);
    ok_hex(GetGroupAttributes(Impersonation, &WorldSid), Attributes);

    /* A group that is not there, and one that is enabled already */
    Groups.Groups[0].Sid = &AbsentSid;
    Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, 0, NULL, NULL);
    ok_hex(Status, STATUS_NOT_ALL_ASSIGNED);
    Groups.Groups[0].Sid = &WorldSid;
    Groups.Groups[0].Attributes = SE_GROUP_ENABLED;
    Previous.GroupCount = 0x55;
    Size = 0x55;
    Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, sizeof(Previous), &Previous, &Size);
    ok_hex(Status, STATUS_SUCCESS);
    ok_long(Previous.GroupCount, 0);
    ok_hex(GetGroupAttributes(Impersonation, &WorldSid), Attributes);
    Status = NtQueryInformationToken(Impersonation, TokenStatistics, &After, sizeof(After), &Size);
    ok_hex(Status, STATUS_SUCCESS);
    ok(RtlEqualLuid(&Before.ModifiedId, &After.ModifiedId), "The token was modified\n");

    /* Administrators: also the owner of new objects if the process has this group */
    if (!IsMember(Impersonation, AdminsSid))
    {
        skip("Not an administrator\n");
    }
    else
    {
        Groups.Groups[0].Sid = AdminsSid;
        Groups.Groups[0].Attributes = 0;
        Status = NtFilterToken(Impersonation, 0, &Groups, NULL, NULL, &Filtered);
        ok_hex(Status, STATUS_SUCCESS);
        ok(!IsMember(Filtered, AdminsSid), "Administrators is still enabled\n");
        ok_hex(GetGroupAttributes(Filtered, AdminsSid) & (SE_GROUP_ENABLED | SE_GROUP_USE_FOR_DENY_ONLY),
               SE_GROUP_USE_FOR_DENY_ONLY);
        Status = NtQueryInformationToken(Filtered, TokenOwner, Owner, sizeof(OwnerBuffer), &Size);
        ok_hex(Status, STATUS_SUCCESS);
        ok(!RtlEqualSid(Owner->Owner, AdminsSid), "Administrators is still the owner\n");
        NtClose(Filtered);
    }

    RtlFreeSid(AdminsSid);
    NtClose(Impersonation);
    NtClose(Token);
}

/* Switch a group that is not mandatory off and on */
static
VOID
Test_AdjustGroups(VOID)
{
    SECURITY_QUALITY_OF_SERVICE Qos = { sizeof(Qos), SecurityImpersonation, SECURITY_STATIC_TRACKING, FALSE };
    OBJECT_ATTRIBUTES ObjectAttributes;
    PTOKEN_GROUPS All, Previous;
    TOKEN_GROUPS Groups;
    BYTE Buffer[sizeof(TOKEN_GROUPS) + SECURITY_MAX_SID_SIZE];
    HANDLE Token, Impersonation;
    ULONG i, Needed, Attributes;
    NTSTATUS Status;
    PSID Sid;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &Token);
    ok_hex(Status, STATUS_SUCCESS);
    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    ObjectAttributes.SecurityQualityOfService = &Qos;
    Status = NtDuplicateToken(Token, TOKEN_QUERY | TOKEN_IMPERSONATE | TOKEN_ADJUST_GROUPS,
                              &ObjectAttributes, FALSE, TokenImpersonation, &Impersonation);
    ok_hex(Status, STATUS_SUCCESS);
    NtClose(Token);
    if (!NT_SUCCESS(Status))
        return;

    All = QueryGroups(Impersonation);
    if (All == NULL)
    {
        NtClose(Impersonation);
        return;
    }

    for (i = 0; i < All->GroupCount; i++)
    {
        if ((All->Groups[i].Attributes & (SE_GROUP_MANDATORY | SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT)) ==
            (SE_GROUP_ENABLED | SE_GROUP_ENABLED_BY_DEFAULT))
        {
            break;
        }
    }

    if (i == All->GroupCount)
    {
        skip("All groups are mandatory\n");
    }
    else
    {
        Sid = All->Groups[i].Sid;
        Attributes = All->Groups[i].Attributes;
        Groups.GroupCount = 1;
        Groups.Groups[0].Sid = Sid;
        Groups.Groups[0].Attributes = 0;
        Previous = (PTOKEN_GROUPS)Buffer;

        /* A buffer that is too small: nothing changes */
        Needed = 0;
        Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, sizeof(ULONG), Previous, &Needed);
        ok_hex(Status, STATUS_BUFFER_TOO_SMALL);
        ok(Needed >= FIELD_OFFSET(TOKEN_GROUPS, Groups[1]) + RtlLengthSid(Sid) && Needed <= sizeof(Buffer),
           "Needed = %lu\n", Needed);
        ok_hex(GetGroupAttributes(Impersonation, Sid), Attributes);

        /* Off */
        RtlFillMemory(Buffer, sizeof(Buffer), 0x55);
        Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, sizeof(Buffer), Previous, &Needed);
        ok_hex(Status, STATUS_SUCCESS);
        ok_hex(GetGroupAttributes(Impersonation, Sid), Attributes & ~SE_GROUP_ENABLED);
        ok(!IsMember(Impersonation, Sid), "The group is still enabled\n");
        ok_long(Previous->GroupCount, 1);
        ok_hex(Previous->Groups[0].Attributes, Attributes);
        ok((PBYTE)Previous->Groups[0].Sid > Buffer && (PBYTE)Previous->Groups[0].Sid < Buffer + sizeof(Buffer),
           "The SID %p is not in the buffer %p\n", Previous->Groups[0].Sid, Buffer);
        if ((PBYTE)Previous->Groups[0].Sid > Buffer && (PBYTE)Previous->Groups[0].Sid < Buffer + sizeof(Buffer))
        {
            ok(RtlEqualSid(Previous->Groups[0].Sid, Sid), "Wrong SID\n");

            /* On again with what we got */
            Status = NtAdjustGroupsToken(Impersonation, FALSE, Previous, 0, NULL, NULL);
            ok_hex(Status, STATUS_SUCCESS);
            ok_hex(GetGroupAttributes(Impersonation, Sid), Attributes);
            ok(IsMember(Impersonation, Sid), "The group is disabled\n");
        }

        /* Off, and back to the default */
        Status = NtAdjustGroupsToken(Impersonation, FALSE, &Groups, 0, NULL, NULL);
        ok_hex(Status, STATUS_SUCCESS);
        ok(!IsMember(Impersonation, Sid), "The group is still enabled\n");
        Status = NtAdjustGroupsToken(Impersonation, TRUE, NULL, 0, NULL, NULL);
        ok_hex(Status, STATUS_SUCCESS);
        ok_hex(GetGroupAttributes(Impersonation, Sid), Attributes);
        ok(IsMember(Impersonation, Sid), "The group is disabled\n");
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, All);
    NtClose(Impersonation);
}

START_TEST(NtFilterToken)
{
    NTSTATUS Status;
    HANDLE FilteredToken, Token;
    TOKEN_PRIVILEGES Priv;
    ULONG Size;
    PTOKEN_STATISTICS TokenStats;

    /* We don't give a token */
    Status = NtFilterToken(NULL,
                           0,
                           NULL,
                           NULL,
                           NULL,
                           &FilteredToken);
    ok_hex(Status, STATUS_INVALID_HANDLE);

    /* Get the token from process now */
    Token = GetTokenProcess();

    /* We don't give any privileges to delete */
    Status = NtFilterToken(Token,
                           0,
                           NULL,
                           NULL,
                           NULL,
                           &FilteredToken);
    ok_hex(Status, STATUS_SUCCESS);

    /* Query the total size to hold the statistics */
    Status = NtQueryInformationToken(Token, TokenStatistics, NULL, 0, &Size);
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_TOO_SMALL)
    {
        skip("Failed to query the total size for token statistics structure! (Status -> 0x%lx)\n", Status);
        return;
    }

    /* Total size queried, time to allocate our buffer based on that size */
    TokenStats = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (TokenStats == NULL)
    {
        skip("Failed to allocate our token statistics buffer!\n");
        return;
    }

    /* Time to query our token statistics, prior disabling token's privileges */
    Status = NtQueryInformationToken(Token, TokenStatistics, TokenStats, Size, &Size);
    if (!NT_SUCCESS(Status))
    {
        skip("Failed to query the token statistics! (Status -> 0x%lx)\n", Status);
        return;
    }

    trace("Number of privileges before token filtering -- %lu\n\n", TokenStats->PrivilegeCount);

    /* Disable the privileges and make the token a safer inert one */
    Status = NtFilterToken(Token,
                           DISABLE_MAX_PRIVILEGE | SANDBOX_INERT,
                           NULL,
                           NULL,
                           NULL,
                           &FilteredToken);
    ok_hex(Status, STATUS_SUCCESS);

    /* We've disabled privileges, query the stats again */
    Status = NtQueryInformationToken(FilteredToken, TokenStatistics, TokenStats, Size, &Size);
    if (!NT_SUCCESS(Status))
    {
        skip("Failed to query the token statistics! (Status -> 0x%lx)\n", Status);
        return;
    }

    trace("Number of privileges after token filtering (privileges disabled with DISABLE_MAX_PRIVILEGE) -- %lu\n\n", TokenStats->PrivilegeCount);

    /* Close the filtered token and do another test */
    CloseHandle(FilteredToken);

    /* Fill in a privilege to delete */
    Priv.PrivilegeCount = 1;

    Priv.Privileges[0].Luid = RtlConvertUlongToLuid(SE_BACKUP_PRIVILEGE);
    Priv.Privileges[0].Attributes = 0;

    /* Delete the privileges */
    Status = NtFilterToken(Token,
                           0,
                           NULL,
                           &Priv,
                           NULL,
                           &FilteredToken);
    ok_hex(Status, STATUS_SUCCESS);

    /* We've deleted a privilege, query the stats again */
    Status = NtQueryInformationToken(FilteredToken, TokenStatistics, TokenStats, Size, &Size);
    if (!NT_SUCCESS(Status))
    {
        skip("Failed to query the token statistics! (Status -> 0x%lx)\n", Status);
        return;
    }

    trace("Number of privileges after token filtering (manually deleted privilege) -- %lu\n\n", TokenStats->PrivilegeCount);

    /* We're done */
    RtlFreeHeap(RtlGetProcessHeap(), 0, TokenStats);
    CloseHandle(Token);
    CloseHandle(FilteredToken);

    Test_DisableGroups();
    Test_AdjustGroups();
}
