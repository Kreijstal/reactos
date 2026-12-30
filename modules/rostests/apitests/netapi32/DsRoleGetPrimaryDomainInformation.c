/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Tests for DsRoleGetPrimaryDomainInformation
 * COPYRIGHT:   Copyright 2017 Colin Finck (colin@reactos.org)
 *              Copyright 2018 Serge Gautherie <reactos-git_serge_171003@gautherie.fr>
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <dsrole.h>
#include <ntsecapi.h>

/* The name is the one of the primary domain, a workgroup here, and not the
 * name of the domain of the local accounts, which is the computer name */
static void CheckDomainName(PCWSTR pszName)
{
    LSA_OBJECT_ATTRIBUTES ObjectAttributes = { sizeof(ObjectAttributes) };
    PPOLICY_PRIMARY_DOMAIN_INFO pPrimary = NULL;
    LSA_HANDLE hPolicy;
    NTSTATUS Status;
    SIZE_T Length;

    Status = LsaOpenPolicy(NULL, &ObjectAttributes, POLICY_VIEW_LOCAL_INFORMATION, &hPolicy);
    ok(Status == 0, "LsaOpenPolicy returned 0x%lx\n", Status);
    if (Status != 0)
        return;

    Status = LsaQueryInformationPolicy(hPolicy, PolicyPrimaryDomainInformation, (PVOID*)&pPrimary);
    ok(Status == 0, "LsaQueryInformationPolicy returned 0x%lx\n", Status);
    if (Status == 0)
    {
        Length = pPrimary->Name.Length / sizeof(WCHAR);
        ok(wcslen(pszName) == Length && !wcsncmp(pszName, pPrimary->Name.Buffer, Length),
           "Got the domain %S, expected %.*S\n", pszName, (int)Length, pPrimary->Name.Buffer);
        LsaFreeMemory(pPrimary);
    }
    LsaClose(hPolicy);
}

START_TEST(DsRoleGetPrimaryDomainInformation)
{
    DWORD dwErrorCode, i;
    PDSROLE_PRIMARY_DOMAIN_INFO_BASIC pInfo = NULL;

    // Get information about the domain membership of this computer.
    dwErrorCode = DsRoleGetPrimaryDomainInformation(NULL, DsRolePrimaryDomainInfoBasic, (PBYTE*)&pInfo);
    ok(dwErrorCode == ERROR_SUCCESS, "DsRoleGetPrimaryDomainInformation returns %lu!\n", dwErrorCode);
    if (pInfo == NULL)
    {
        skip("pInfo is NULL\n");
        return;
    }

    ok(pInfo->MachineRole >= DsRole_RoleStandaloneWorkstation && pInfo->MachineRole <= DsRole_RolePrimaryDomainController, "pInfo->MachineRole is %u!\n", pInfo->MachineRole);
    ok(pInfo->DomainNameFlat != NULL, "No domain name\n");
    if (pInfo->DomainNameFlat != NULL)
        CheckDomainName(pInfo->DomainNameFlat);
    DsRoleFreeMemory(pInfo);

    /* The LSA must survive its own cleanup of the answers */
    for (i = 0; i < 2000; i++)
    {
        pInfo = NULL;
        dwErrorCode = DsRoleGetPrimaryDomainInformation(NULL, DsRolePrimaryDomainInfoBasic, (PBYTE*)&pInfo);
        if (dwErrorCode != ERROR_SUCCESS || pInfo == NULL)
            break;
        DsRoleFreeMemory(pInfo);
    }
    ok(i == 2000, "Call %lu failed with %lu\n", i, dwErrorCode);
}
