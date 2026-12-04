/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS system libraries
 * FILE:            lib/advapi32/sec/sec.c
 * PURPOSE:         Security descriptor functions
 * PROGRAMMER:      Ariadne ( ariadne@xs4all.nl)
 *                  Steven Edwards ( Steven_Ed4153@yahoo.com )
 *                  Andrew Greenwood ( silverblade_uk@hotmail.com )
 * UPDATE HISTORY:
 *                  Created 01/11/98
 */

#include <advapi32.h>
WINE_DEFAULT_DEBUG_CHANNEL(advapi);

/*
 * @implemented
 */
BOOL
WINAPI
GetSecurityDescriptorControl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                             PSECURITY_DESCRIPTOR_CONTROL pControl,
                             LPDWORD lpdwRevision)
{
    NTSTATUS Status;

    Status = RtlGetControlSecurityDescriptor(pSecurityDescriptor,
                                             pControl,
                                             (PULONG)lpdwRevision);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
GetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                          LPBOOL lpbDaclPresent,
                          PACL *pDacl,
                          LPBOOL lpbDaclDefaulted)
{
    BOOLEAN DaclPresent;
    BOOLEAN DaclDefaulted;
    NTSTATUS Status;

    Status = RtlGetDaclSecurityDescriptor(pSecurityDescriptor,
                                          &DaclPresent,
                                          pDacl,
                                          &DaclDefaulted);
    *lpbDaclPresent = (BOOL)DaclPresent;
    *lpbDaclDefaulted = (BOOL)DaclDefaulted;

    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
GetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                           PSID *pGroup,
                           LPBOOL lpbGroupDefaulted)
{
    BOOLEAN GroupDefaulted;
    NTSTATUS Status;

    Status = RtlGetGroupSecurityDescriptor(pSecurityDescriptor,
                                           pGroup,
                                           &GroupDefaulted);
    *lpbGroupDefaulted = (BOOL)GroupDefaulted;

    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
GetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                           PSID *pOwner,
                           LPBOOL lpbOwnerDefaulted)
{
    BOOLEAN OwnerDefaulted;
    NTSTATUS Status;

    Status = RtlGetOwnerSecurityDescriptor(pSecurityDescriptor,
                                           pOwner,
                                           &OwnerDefaulted);
    *lpbOwnerDefaulted = (BOOL)OwnerDefaulted;

    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
DWORD
WINAPI
GetSecurityDescriptorRMControl(PSECURITY_DESCRIPTOR SecurityDescriptor,
                               PUCHAR RMControl)
{
    if (!RtlGetSecurityDescriptorRMControl(SecurityDescriptor,
                                           RMControl))
        return ERROR_INVALID_DATA;

    return ERROR_SUCCESS;
}


/*
 * @implemented
 */
BOOL
WINAPI
GetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                          LPBOOL lpbSaclPresent,
                          PACL *pSacl,
                          LPBOOL lpbSaclDefaulted)
{
    BOOLEAN SaclPresent;
    BOOLEAN SaclDefaulted;
    NTSTATUS Status;

    Status = RtlGetSaclSecurityDescriptor(pSecurityDescriptor,
                                          &SaclPresent,
                                          pSacl,
                                          &SaclDefaulted);
    *lpbSaclPresent = (BOOL)SaclPresent;
    *lpbSaclDefaulted = (BOOL)SaclDefaulted;

    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
IsValidSecurityDescriptor(PSECURITY_DESCRIPTOR pSecurityDescriptor)
{
    BOOLEAN Result;

    Result = RtlValidSecurityDescriptor (pSecurityDescriptor);
    if (Result == FALSE)
        SetLastError(RtlNtStatusToDosError(STATUS_INVALID_SECURITY_DESCR));

    return (BOOL)Result;
}

/*
 * @implemented
 */
BOOL
WINAPI
MakeAbsoluteSD2(IN OUT PSECURITY_DESCRIPTOR pSelfRelativeSecurityDescriptor,
                OUT LPDWORD lpdwBufferSize)
{
    NTSTATUS Status;

    Status = RtlSelfRelativeToAbsoluteSD2(pSelfRelativeSecurityDescriptor,
                                          lpdwBufferSize);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
MakeSelfRelativeSD(PSECURITY_DESCRIPTOR pAbsoluteSecurityDescriptor,
                   PSECURITY_DESCRIPTOR pSelfRelativeSecurityDescriptor,
                   LPDWORD lpdwBufferLength)
{
    NTSTATUS Status;

    Status = RtlAbsoluteToSelfRelativeSD(pAbsoluteSecurityDescriptor,
                                         pSelfRelativeSecurityDescriptor,
                                         (PULONG)lpdwBufferLength);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
SetSecurityDescriptorControl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                             SECURITY_DESCRIPTOR_CONTROL ControlBitsOfInterest,
                             SECURITY_DESCRIPTOR_CONTROL ControlBitsToSet)
{
    NTSTATUS Status;

    Status = RtlSetControlSecurityDescriptor(pSecurityDescriptor,
                                             ControlBitsOfInterest,
                                             ControlBitsToSet);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
SetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                          BOOL bDaclPresent,
                          PACL pDacl,
                          BOOL bDaclDefaulted)
{
    NTSTATUS Status;

    Status = RtlSetDaclSecurityDescriptor(pSecurityDescriptor,
                                          bDaclPresent,
                                          pDacl,
                                          bDaclDefaulted);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
SetSecurityDescriptorGroup(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                           PSID pGroup,
                           BOOL bGroupDefaulted)
{
    NTSTATUS Status;

    Status = RtlSetGroupSecurityDescriptor(pSecurityDescriptor,
                                           pGroup,
                                           bGroupDefaulted);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOL
WINAPI
SetSecurityDescriptorOwner(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                           PSID pOwner,
                           BOOL bOwnerDefaulted)
{
    NTSTATUS Status;

    Status = RtlSetOwnerSecurityDescriptor(pSecurityDescriptor,
                                           pOwner,
                                           bOwnerDefaulted);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
DWORD
WINAPI
SetSecurityDescriptorRMControl(PSECURITY_DESCRIPTOR SecurityDescriptor,
                               PUCHAR RMControl)
{
    RtlSetSecurityDescriptorRMControl(SecurityDescriptor,
                                      RMControl);

    return ERROR_SUCCESS;
}


/*
 * @implemented
 */
BOOL
WINAPI
SetSecurityDescriptorSacl(PSECURITY_DESCRIPTOR pSecurityDescriptor,
                          BOOL bSaclPresent,
                          PACL pSacl,
                          BOOL bSaclDefaulted)
{
    NTSTATUS Status;

    Status = RtlSetSaclSecurityDescriptor(pSecurityDescriptor,
                                          bSaclPresent,
                                          pSacl,
                                          bSaclDefaulted);
    if (!NT_SUCCESS(Status))
    {
        SetLastError(RtlNtStatusToDosError(Status));
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
VOID
WINAPI
QuerySecurityAccessMask(IN SECURITY_INFORMATION SecurityInformation,
                        OUT LPDWORD DesiredAccess)
{
    *DesiredAccess = 0;

    if (SecurityInformation & (OWNER_SECURITY_INFORMATION |
                               GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION))
    {
        *DesiredAccess |= READ_CONTROL;
    }

    if (SecurityInformation & SACL_SECURITY_INFORMATION)
        *DesiredAccess |= ACCESS_SYSTEM_SECURITY;
}


/*
 * @implemented
 */
VOID
WINAPI
SetSecurityAccessMask(IN SECURITY_INFORMATION SecurityInformation,
                      OUT LPDWORD DesiredAccess)
{
    *DesiredAccess = 0;

    if (SecurityInformation & (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION))
        *DesiredAccess |= WRITE_OWNER;

    if (SecurityInformation & DACL_SECURITY_INFORMATION)
        *DesiredAccess |= WRITE_DAC;

    if (SecurityInformation & SACL_SECURITY_INFORMATION)
        *DesiredAccess |= ACCESS_SYSTEM_SECURITY;
}


/*
 * @unimplemented
 */
BOOL
WINAPI
ConvertToAutoInheritPrivateObjectSecurity(IN PSECURITY_DESCRIPTOR ParentDescriptor,
                                          IN PSECURITY_DESCRIPTOR CurrentSecurityDescriptor,
                                          OUT PSECURITY_DESCRIPTOR* NewSecurityDescriptor,
                                          IN GUID* ObjectType,
                                          IN BOOLEAN IsDirectoryObject,
                                          IN PGENERIC_MAPPING GenericMapping)
{
    UNIMPLEMENTED;
    return FALSE;
}


/* The SID a trustee names, in a LocalAlloc'ed copy the caller frees */
static
DWORD
BsdGetTrusteeSid(IN PTRUSTEE_W Trustee,
                 OUT PSID *Sid)
{
    PSID Source = NULL;
    PTOKEN_USER UserInfo = NULL;
    DWORD Length, DomainLength;
    SID_NAME_USE Use;
    HANDLE Token;
    DWORD Error = ERROR_SUCCESS;

    *Sid = NULL;
    switch (Trustee->TrusteeForm)
    {
        case TRUSTEE_IS_SID:
            Source = (PSID)Trustee->ptstrName;
            break;

        case TRUSTEE_IS_OBJECTS_AND_SID:
            Source = ((POBJECTS_AND_SID)Trustee->ptstrName)->pSid;
            break;

        case TRUSTEE_IS_NAME:
            if (!Trustee->ptstrName)
                return ERROR_INVALID_PARAMETER;

            if (!wcscmp(Trustee->ptstrName, L"CURRENT_USER"))
            {
                /* The user of the thread's token, else the process's */
                if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &Token) &&
                    !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token))
                {
                    return GetLastError();
                }
                Length = 0;
                GetTokenInformation(Token, TokenUser, NULL, 0, &Length);
                UserInfo = LocalAlloc(LMEM_FIXED, Length);
                if (!UserInfo)
                    Error = ERROR_NOT_ENOUGH_MEMORY;
                else if (!GetTokenInformation(Token, TokenUser, UserInfo, Length, &Length))
                    Error = GetLastError();
                CloseHandle(Token);
                if (Error == ERROR_SUCCESS)
                    Source = UserInfo->User.Sid;
                break;
            }

            Length = DomainLength = 0;
            LookupAccountNameW(NULL, Trustee->ptstrName, NULL, &Length, NULL, &DomainLength, &Use);
            if (Length == 0)
                return GetLastError();
            *Sid = LocalAlloc(LMEM_FIXED, Length + DomainLength * sizeof(WCHAR));
            if (!*Sid)
                return ERROR_NOT_ENOUGH_MEMORY;
            if (!LookupAccountNameW(NULL, Trustee->ptstrName, *Sid, &Length,
                                    (PWSTR)((PUCHAR)*Sid + Length), &DomainLength, &Use))
            {
                Error = GetLastError();
                LocalFree(*Sid);
                *Sid = NULL;
            }
            return Error;

        default:
            return ERROR_INVALID_PARAMETER;
    }

    if (Error == ERROR_SUCCESS)
    {
        if (!Source || !RtlValidSid(Source))
        {
            Error = ERROR_INVALID_SID;
        }
        else
        {
            Length = RtlLengthSid(Source);
            *Sid = LocalAlloc(LMEM_FIXED, Length);
            if (*Sid)
                RtlCopySid(Length, *Sid, Source);
            else
                Error = ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    if (UserInfo)
        LocalFree(UserInfo);
    return Error;
}

/*
 * @implemented
 *
 * A new self-relative descriptor: the old one (if any) with the owner and
 * group replaced by the given trustees and the access and audit entries
 * merged into its DACL and SACL the way SetEntriesInAcl merges them.
 */
DWORD
WINAPI
BuildSecurityDescriptorW(IN PTRUSTEE_W pOwner  OPTIONAL,
                         IN PTRUSTEE_W pGroup  OPTIONAL,
                         IN ULONG cCountOfAccessEntries,
                         IN PEXPLICIT_ACCESS_W pListOfAccessEntries  OPTIONAL,
                         IN ULONG cCountOfAuditEntries,
                         IN PEXPLICIT_ACCESS_W pListOfAuditEntries  OPTIONAL,
                         IN PSECURITY_DESCRIPTOR pOldSD  OPTIONAL,
                         OUT PULONG pSizeNewSD,
                         OUT PSECURITY_DESCRIPTOR* pNewSD)
{
    static const SECURITY_DESCRIPTOR_CONTROL KeptControl =
        SE_DACL_AUTO_INHERIT_REQ | SE_SACL_AUTO_INHERIT_REQ |
        SE_DACL_AUTO_INHERITED | SE_SACL_AUTO_INHERITED |
        SE_DACL_PROTECTED | SE_SACL_PROTECTED;
    SECURITY_DESCRIPTOR_CONTROL Control = 0;
    SECURITY_DESCRIPTOR AbsoluteSD;
    PSID Owner = NULL, Group = NULL, NewOwner = NULL, NewGroup = NULL;
    PACL Dacl = NULL, Sacl = NULL, NewDacl = NULL, NewSacl = NULL;
    BOOLEAN DaclPresent = FALSE, SaclPresent = FALSE, Defaulted;
    PSECURITY_DESCRIPTOR Result = NULL;
    NTSTATUS Status;
    ULONG Revision, Size;
    DWORD Error;

    if (!pSizeNewSD || !pNewSD)
        return ERROR_INVALID_PARAMETER;
    if ((cCountOfAccessEntries && !pListOfAccessEntries) ||
        (cCountOfAuditEntries && !pListOfAuditEntries))
    {
        return ERROR_INVALID_PARAMETER;
    }

    if (pOldSD)
    {
        Status = RtlGetControlSecurityDescriptor(pOldSD, &Control, &Revision);
        if (!NT_SUCCESS(Status))
            return RtlNtStatusToDosError(Status);

        if (!(Control & SE_SELF_RELATIVE))
            return ERROR_INVALID_SECURITY_DESCR;

        RtlGetOwnerSecurityDescriptor(pOldSD, &Owner, &Defaulted);
        RtlGetGroupSecurityDescriptor(pOldSD, &Group, &Defaulted);
        RtlGetDaclSecurityDescriptor(pOldSD, &DaclPresent, &Dacl, &Defaulted);
        RtlGetSaclSecurityDescriptor(pOldSD, &SaclPresent, &Sacl, &Defaulted);
    }

    if (pOwner)
    {
        Error = BsdGetTrusteeSid(pOwner, &NewOwner);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Owner = NewOwner;
    }
    if (pGroup)
    {
        Error = BsdGetTrusteeSid(pGroup, &NewGroup);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Group = NewGroup;
    }
    if (cCountOfAccessEntries)
    {
        Error = SetEntriesInAclW(cCountOfAccessEntries, pListOfAccessEntries,
                                 DaclPresent ? Dacl : NULL, &NewDacl);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Dacl = NewDacl;
        DaclPresent = TRUE;
    }
    if (cCountOfAuditEntries)
    {
        Error = SetEntriesInAclW(cCountOfAuditEntries, pListOfAuditEntries,
                                 SaclPresent ? Sacl : NULL, &NewSacl);
        if (Error != ERROR_SUCCESS)
            goto Cleanup;
        Sacl = NewSacl;
        SaclPresent = TRUE;
    }

    RtlCreateSecurityDescriptor(&AbsoluteSD, SECURITY_DESCRIPTOR_REVISION);
    RtlSetOwnerSecurityDescriptor(&AbsoluteSD, Owner, FALSE);
    RtlSetGroupSecurityDescriptor(&AbsoluteSD, Group, FALSE);
    if (DaclPresent)
        RtlSetDaclSecurityDescriptor(&AbsoluteSD, TRUE, Dacl, FALSE);
    if (SaclPresent)
        RtlSetSaclSecurityDescriptor(&AbsoluteSD, TRUE, Sacl, FALSE);
    if (Control & KeptControl)
        RtlSetControlSecurityDescriptor(&AbsoluteSD, Control & KeptControl, Control & KeptControl);

    Size = 0;
    RtlMakeSelfRelativeSD(&AbsoluteSD, NULL, &Size);
    Result = LocalAlloc(LMEM_FIXED, Size);
    if (!Result)
    {
        Error = ERROR_NOT_ENOUGH_MEMORY;
        goto Cleanup;
    }
    Status = RtlMakeSelfRelativeSD(&AbsoluteSD, Result, &Size);
    if (!NT_SUCCESS(Status))
    {
        Error = RtlNtStatusToDosError(Status);
        LocalFree(Result);
        goto Cleanup;
    }

    *pNewSD = Result;
    *pSizeNewSD = Size;
    Error = ERROR_SUCCESS;

Cleanup:
    if (NewOwner) LocalFree(NewOwner);
    if (NewGroup) LocalFree(NewGroup);
    if (NewDacl) LocalFree(NewDacl);
    if (NewSacl) LocalFree(NewSacl);
    return Error;
}


/*
 * @unimplemented
 */
DWORD
WINAPI
BuildSecurityDescriptorA(IN PTRUSTEE_A pOwner  OPTIONAL,
                         IN PTRUSTEE_A pGroup  OPTIONAL,
                         IN ULONG cCountOfAccessEntries,
                         IN PEXPLICIT_ACCESS_A pListOfAccessEntries  OPTIONAL,
                         IN ULONG cCountOfAuditEntries,
                         IN PEXPLICIT_ACCESS_A pListOfAuditEntries  OPTIONAL,
                         IN PSECURITY_DESCRIPTOR pOldSD  OPTIONAL,
                         OUT PULONG pSizeNewSD,
                         OUT PSECURITY_DESCRIPTOR* pNewSD)
{
    UNIMPLEMENTED;
    return FALSE;
}

/* EOF */
