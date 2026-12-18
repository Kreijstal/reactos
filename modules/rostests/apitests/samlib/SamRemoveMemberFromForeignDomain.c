/*
 * PROJECT:     ReactOS samlib.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for SamRemoveMemberFromForeignDomain
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <sddl.h>
#define NTOS_MODE_USER
#include <ndk/rtlfuncs.h>
#include <ntsam.h>

static BOOL
IsAliasMember(SAM_HANDLE Alias, PSID Sid)
{
    PSID *Members = NULL;
    ULONG Count = 0, i;
    NTSTATUS Status;
    BOOL Found = FALSE;

    Status = SamGetMembersInAlias(Alias, &Members, &Count);
    ok(Status == STATUS_SUCCESS, "SamGetMembersInAlias returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        return FALSE;
    for (i = 0; i < Count; i++)
    {
        if (EqualSid(Members[i], Sid))
            Found = TRUE;
    }
    if (Members)
        SamFreeMemory(Members);
    return Found;
}

/* A foreign member removed from the domain leaves every alias it was in */
START_TEST(SamRemoveMemberFromForeignDomain)
{
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    SAM_HANDLE Server = NULL, Domain = NULL, Alias = NULL;
    PSID BuiltinSid = NULL, ForeignSid = NULL;
    NTSTATUS Status;

    ok(AllocateAndInitializeSid(&NtAuthority, 1, SECURITY_BUILTIN_DOMAIN_RID,
                                0, 0, 0, 0, 0, 0, 0, &BuiltinSid), "AllocateAndInitializeSid failed\n");
    ok(ConvertStringSidToSidW(L"S-1-5-21-1111-2222-3333-4321", &ForeignSid),
       "ConvertStringSidToSidW failed: %lu\n", GetLastError());
    if (!BuiltinSid || !ForeignSid)
        goto Cleanup;

    Status = SamConnect(NULL, &Server, SAM_SERVER_CONNECT | SAM_SERVER_LOOKUP_DOMAIN, NULL);
    ok(Status == STATUS_SUCCESS, "SamConnect returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = SamOpenDomain(Server, DOMAIN_LOOKUP, BuiltinSid, &Domain);
    ok(Status == STATUS_SUCCESS, "SamOpenDomain returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = SamOpenAlias(Domain, ALIAS_ADD_MEMBER | ALIAS_REMOVE_MEMBER | ALIAS_LIST_MEMBERS,
                          DOMAIN_ALIAS_RID_GUESTS, &Alias);
    ok(Status == STATUS_SUCCESS, "SamOpenAlias returned 0x%08lx\n", Status);
    if (!NT_SUCCESS(Status))
        goto Cleanup;

    Status = SamAddMemberToAlias(Alias, ForeignSid);
    ok(Status == STATUS_SUCCESS, "SamAddMemberToAlias returned 0x%08lx\n", Status);
    ok(IsAliasMember(Alias, ForeignSid), "The member was not added\n");

    Status = SamRemoveMemberFromForeignDomain(Domain, ForeignSid);
    ok(Status == STATUS_SUCCESS, "SamRemoveMemberFromForeignDomain returned 0x%08lx\n", Status);
    ok(!IsAliasMember(Alias, ForeignSid), "The member is still in the alias\n");

    /* Leave the alias as it was */
    if (IsAliasMember(Alias, ForeignSid))
        SamRemoveMemberFromAlias(Alias, ForeignSid);

Cleanup:
    if (Alias)
        SamCloseHandle(Alias);
    if (Domain)
        SamCloseHandle(Domain);
    if (Server)
        SamCloseHandle(Server);
    if (ForeignSid)
        LocalFree(ForeignSid);
    if (BuiltinSid)
        FreeSid(BuiltinSid);
}
