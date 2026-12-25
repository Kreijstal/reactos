/*
 * ReactOS Control ACLs Program
 * Copyright (C) 2006 Thomas Weidenmueller
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "precomp.h"

/* command line options */
static BOOL OptionT = FALSE, OptionE = FALSE, OptionC = FALSE;

/* the last error, it does not end the program with /C */
static DWORD ExitCode = ERROR_SUCCESS;

#define MAX_PATH_LENGTH (2 * MAX_PATH)

static GENERIC_MAPPING FileGenericMapping =
{
    FILE_GENERIC_READ,
    FILE_GENERIC_WRITE,
    FILE_GENERIC_EXECUTE,
    FILE_ALL_ACCESS
};


static VOID
PrintError(DWORD dwError)
{
    if (dwError == ERROR_SUCCESS)
        return;

    ConMsgPuts(StdErr, FORMAT_MESSAGE_FROM_SYSTEM,
               NULL, dwError, LANG_USER_DEFAULT);
}

static BOOL
PrintFileDacl(IN LPCTSTR FileName)
{
    PSECURITY_DESCRIPTOR SecurityDescriptor;
    DWORD SDSize = 0;
    TCHAR FullFileName[MAX_PATH_LENGTH];
    BOOL Error = FALSE, Ret = FALSE;

    if (FAILED(StringCchCopy(FullFileName, ARRAYSIZE(FullFileName), FileName)))
    {
        /* file name too long */
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }

    /* find out how much memory we need */
    if (!GetFileSecurity(FullFileName,
                         DACL_SECURITY_INFORMATION,
                         NULL,
                         0,
                         &SDSize) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER)
    {
        return FALSE;
    }

    SecurityDescriptor = (PSECURITY_DESCRIPTOR)HeapAlloc(GetProcessHeap(),
                                                         0,
                                                         SDSize);
    if (SecurityDescriptor != NULL)
    {
        if (GetFileSecurity(FullFileName,
                            DACL_SECURITY_INFORMATION,
                            SecurityDescriptor,
                            SDSize,
                            &SDSize))
        {
            PACL Dacl;
            BOOL DaclPresent;
            BOOL DaclDefaulted;

            if (GetSecurityDescriptorDacl(SecurityDescriptor,
                                          &DaclPresent,
                                          &Dacl,
                                          &DaclDefaulted))
            {
                if (DaclPresent)
                {
                    PACCESS_ALLOWED_ACE Ace;
                    DWORD AceIndex = 0;

                    /* dump the ACL */
                    while (GetAce(Dacl,
                                  AceIndex,
                                  (PVOID*)&Ace))
                    {
                        SID_NAME_USE Use;
                        DWORD NameSize = 0;
                        DWORD DomainSize = 0;
                        LPTSTR Name = NULL;
                        LPTSTR Domain = NULL;
                        LPTSTR SidString = NULL;
                        size_t IndentAccess;
                        DWORD AccessMask = Ace->Mask;
                        PSID Sid = (PSID)&Ace->SidStart;

                        /* attempt to translate the SID into a readable string */
                        if (!LookupAccountSid(NULL,
                                              Sid,
                                              Name,
                                              &NameSize,
                                              Domain,
                                              &DomainSize,
                                              &Use))
                        {
                            if (GetLastError() == ERROR_NONE_MAPPED || NameSize == 0)
                            {
                                goto BuildSidString;
                            }
                            else
                            {
                                if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
                                {
                                    Error = TRUE;
                                    break;
                                }

                                Name = (LPTSTR)HeapAlloc(GetProcessHeap(),
                                                         0,
                                                         (NameSize + DomainSize) * sizeof(TCHAR));
                                if (Name == NULL)
                                {
                                    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                                    Error = TRUE;
                                    break;
                                }

                                Domain = Name + NameSize;
                                Name[0] = _T('\0');
                                if (DomainSize != 0)
                                    Domain[0] = _T('\0');
                                if (!LookupAccountSid(NULL,
                                                      Sid,
                                                      Name,
                                                      &NameSize,
                                                      Domain,
                                                      &DomainSize,
                                                      &Use))
                                {
                                    HeapFree(GetProcessHeap(),
                                             0,
                                             Name);
                                    Name = NULL;
                                    goto BuildSidString;
                                }
                            }
                        }
                        else
                        {
BuildSidString:
                            if (!ConvertSidToStringSid(Sid,
                                                       &SidString))
                            {
                                Error = TRUE;
                                break;
                            }
                        }

                        /* print the file name or space */
                        ConPrintf(StdOut, L"%s ", FullFileName);

                        /* attempt to map the SID to a user name */
                        if (AceIndex == 0)
                        {
                            size_t i = 0;

                            /* overwrite the full file name with spaces so we
                               only print the file name once */
                            while (FullFileName[i] != _T('\0'))
                                FullFileName[i++] = _T(' ');
                        }

                        /* print the domain and/or user if possible, or the SID string */
                        if (Name != NULL && Domain[0] != _T('\0'))
                        {
                            ConPrintf(StdOut, L"%s\\%s:", Domain, Name);
                            IndentAccess = _tcslen(Domain) + _tcslen(Name);
                        }
                        else
                        {
                            LPTSTR DisplayString = (Name != NULL ? Name : SidString);

                            ConPrintf(StdOut, L"%s:", DisplayString);
                            IndentAccess = _tcslen(DisplayString);
                        }

                        /* print the ACE Flags */
                        if (Ace->Header.AceFlags & CONTAINER_INHERIT_ACE)
                        {
                            IndentAccess += (size_t)ConResPuts(StdOut, IDS_ABBR_CI);
                        }
                        if (Ace->Header.AceFlags & OBJECT_INHERIT_ACE)
                        {
                            IndentAccess += (size_t)ConResPuts(StdOut, IDS_ABBR_OI);
                        }
                        if (Ace->Header.AceFlags & INHERIT_ONLY_ACE)
                        {
                            IndentAccess += (size_t)ConResPuts(StdOut, IDS_ABBR_IO);
                        }

                        IndentAccess += 2;

                        /* print the access rights */
                        MapGenericMask(&AccessMask,
                                       &FileGenericMapping);
                        if (Ace->Header.AceType & ACCESS_DENIED_ACE_TYPE)
                        {
                            if (AccessMask == FILE_ALL_ACCESS)
                            {
                                ConResPuts(StdOut, IDS_ABBR_NONE);
                            }
                            else
                            {
                                ConResPuts(StdOut, IDS_DENY);
                                goto PrintSpecialAccess;
                            }
                        }
                        else
                        {
                            if (AccessMask == FILE_ALL_ACCESS)
                            {
                                ConResPuts(StdOut, IDS_ABBR_FULL);
                            }
                            else if (!(Ace->Mask & (GENERIC_READ | GENERIC_EXECUTE)) &&
                                     AccessMask == (FILE_GENERIC_READ | FILE_EXECUTE))
                            {
                                ConResPuts(StdOut, IDS_ABBR_READ);
                            }
                            else if (AccessMask == (FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_EXECUTE | DELETE))
                            {
                                ConResPuts(StdOut, IDS_ABBR_CHANGE);
                            }
                            else if (AccessMask == FILE_GENERIC_WRITE)
                            {
                                ConResPuts(StdOut, IDS_ABBR_WRITE);
                            }
                            else
                            {
                                DWORD x;
                                static const struct
                                {
                                    DWORD Access;
                                    UINT uID;
                                }
                                AccessRights[] =
                                {
                                    {FILE_WRITE_ATTRIBUTES, IDS_FILE_WRITE_ATTRIBUTES},
                                    {FILE_READ_ATTRIBUTES, IDS_FILE_READ_ATTRIBUTES},
                                    {FILE_DELETE_CHILD, IDS_FILE_DELETE_CHILD},
                                    {FILE_EXECUTE, IDS_FILE_EXECUTE},
                                    {FILE_WRITE_EA, IDS_FILE_WRITE_EA},
                                    {FILE_READ_EA, IDS_FILE_READ_EA},
                                    {FILE_APPEND_DATA, IDS_FILE_APPEND_DATA},
                                    {FILE_WRITE_DATA, IDS_FILE_WRITE_DATA},
                                    {FILE_READ_DATA, IDS_FILE_READ_DATA},
                                    {FILE_GENERIC_EXECUTE, IDS_FILE_GENERIC_EXECUTE},
                                    {FILE_GENERIC_WRITE, IDS_FILE_GENERIC_WRITE},
                                    {FILE_GENERIC_READ, IDS_FILE_GENERIC_READ},
                                    {GENERIC_ALL, IDS_GENERIC_ALL},
                                    {GENERIC_EXECUTE, IDS_GENERIC_EXECUTE},
                                    {GENERIC_WRITE, IDS_GENERIC_WRITE},
                                    {GENERIC_READ, IDS_GENERIC_READ},
                                    {MAXIMUM_ALLOWED, IDS_MAXIMUM_ALLOWED},
                                    {ACCESS_SYSTEM_SECURITY, IDS_ACCESS_SYSTEM_SECURITY},
                                    {SPECIFIC_RIGHTS_ALL, IDS_SPECIFIC_RIGHTS_ALL},
                                    {STANDARD_RIGHTS_REQUIRED, IDS_STANDARD_RIGHTS_REQUIRED},
                                    {SYNCHRONIZE, IDS_SYNCHRONIZE},
                                    {WRITE_OWNER, IDS_WRITE_OWNER},
                                    {WRITE_DAC, IDS_WRITE_DAC},
                                    {READ_CONTROL, IDS_READ_CONTROL},
                                    {DELETE, IDS_DELETE},
                                    {STANDARD_RIGHTS_ALL, IDS_STANDARD_RIGHTS_ALL},
                                };

                                ConResPuts(StdOut, IDS_ALLOW);

PrintSpecialAccess:
                                ConResPuts(StdOut, IDS_SPECIAL_ACCESS);

                                /* print the special access rights */
                                x = ARRAYSIZE(AccessRights);
                                while (x-- != 0)
                                {
                                    if ((Ace->Mask & AccessRights[x].Access) == AccessRights[x].Access)
                                    {
                                        ConPrintf(StdOut, L"\n%s ", FullFileName);
                                        ConPrintf(StdOut, L"%*s", IndentAccess, L"");
                                        ConResPuts(StdOut, AccessRights[x].uID);
                                    }
                                }

                                ConPuts(StdOut, L"\n");
                            }
                        }

                        ConPuts(StdOut, L"\n");

                        /* free up all resources */
                        if (Name != NULL)
                        {
                            HeapFree(GetProcessHeap(),
                                     0,
                                     Name);
                        }

                        if (SidString != NULL)
                        {
                            LocalFree((HLOCAL)SidString);
                        }

                        AceIndex++;
                    }

                    if (!Error)
                        Ret = TRUE;
                }
                else
                {
                    SetLastError(ERROR_NO_SECURITY_ON_OBJECT);
                }
            }
        }

        HeapFree(GetProcessHeap(),
                 0,
                 SecurityDescriptor);
    }
    else
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    }

    return Ret;
}

/* What /G, /P, /R and /D want for one user */
typedef struct _ACCESS_CHANGE
{
    PSID Sid;
    DWORD Mask;
    TCHAR Option;
    BOOL Deny;
} ACCESS_CHANGE, *PACCESS_CHANGE;

static PACCESS_CHANGE Changes;
static DWORD ChangeCount;

static PSID
GetAccountSid(LPCTSTR Name)
{
    DWORD SidSize = 0, DomainSize = 0, Error;
    SID_NAME_USE Use;
    LPTSTR Domain;
    PSID Sid;

    LookupAccountName(NULL, Name, NULL, &SidSize, NULL, &DomainSize, &Use);
    Error = GetLastError();
    if (Error != ERROR_INSUFFICIENT_BUFFER)
    {
        /* cacls also shows users without a name */
        if (ConvertStringSidToSid(Name, &Sid))
            return Sid;
        SetLastError(Error);
        return NULL;
    }

    Sid = LocalAlloc(LMEM_FIXED, SidSize);
    Domain = LocalAlloc(LMEM_FIXED, max(DomainSize, 1) * sizeof(TCHAR));
    if (Sid == NULL || Domain == NULL)
        Error = ERROR_NOT_ENOUGH_MEMORY;
    else if (!LookupAccountName(NULL, Name, Sid, &SidSize, Domain, &DomainSize, &Use))
        Error = GetLastError();
    else
        Error = ERROR_SUCCESS;

    LocalFree(Domain);
    if (Error != ERROR_SUCCESS)
    {
        LocalFree(Sid);
        SetLastError(Error);
        return NULL;
    }
    return Sid;
}

static BOOL
GetAccessMask(LPCTSTR Perm, TCHAR Option, PACCESS_CHANGE Change)
{
    if (Perm[0] == _T('\0') || Perm[1] != _T('\0'))
        return FALSE;

    switch (Perm[0])
    {
        case _T('N'): case _T('n'):
            /* No access is only possible with /P */
            if (Option != _T('P'))
                return FALSE;
            Change->Mask = FILE_ALL_ACCESS;
            Change->Deny = TRUE;
            return TRUE;
        case _T('R'): case _T('r'):
            Change->Mask = FILE_GENERIC_READ | FILE_EXECUTE;
            return TRUE;
        case _T('W'): case _T('w'):
            Change->Mask = FILE_GENERIC_WRITE;
            return TRUE;
        case _T('C'): case _T('c'):
            Change->Mask = FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_EXECUTE | DELETE;
            return TRUE;
        case _T('F'): case _T('f'):
            Change->Mask = FILE_ALL_ACCESS;
            return TRUE;
    }
    return FALSE;
}

/* Reads the users behind an option, up to the next option */
static DWORD
ParseUsers(int argc, LPTSTR argv[], int *Index, TCHAR Option)
{
    PACCESS_CHANGE Change;
    LPTSTR User, Perm;
    int First = *Index + 1, i;

    for (i = First; i < argc && argv[i][0] != _T('/'); i++)
    {
        User = argv[i];
        Change = &Changes[ChangeCount];
        ZeroMemory(Change, sizeof(*Change));
        Change->Option = Option;

        if (Option == _T('D'))
        {
            Change->Mask = FILE_ALL_ACCESS;
            Change->Deny = TRUE;
        }
        else if (Option != _T('R'))
        {
            Perm = _tcsrchr(User, _T(':'));
            if (Perm == NULL || !GetAccessMask(Perm + 1, Option, Change))
                return ERROR_INVALID_PARAMETER;
            *Perm = _T('\0');
        }

        Change->Sid = GetAccountSid(User);
        if (Change->Sid == NULL)
            return GetLastError();
        ChangeCount++;
    }

    *Index = i - 1;
    return (i == First) ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
}

/*
 * Whether an entry of the old list does not belong into the new one. /P, /R and
 * /D take all entries of the user away. /G adds the new rights to an entry.
 */
static BOOL
IsAceReplaced(PACCESS_ALLOWED_ACE Ace, BYTE NewFlags, PDWORD GrantMasks)
{
    BOOL Replaced = FALSE;
    DWORD i;

    if (Ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE &&
        Ace->Header.AceType != ACCESS_DENIED_ACE_TYPE)
    {
        return FALSE;
    }

    for (i = 0; i < ChangeCount; i++)
    {
        if (!EqualSid(Changes[i].Sid, (PSID)&Ace->SidStart))
            continue;

        if (Changes[i].Option != _T('G'))
        {
            Replaced = TRUE;
        }
        else if (Ace->Header.AceFlags == NewFlags)
        {
            if (Ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE)
                GrantMasks[i] |= Ace->Mask;
            Replaced = TRUE;
        }
    }
    return Replaced;
}

static DWORD
CopyAces(PACL NewDacl, PACL OldDacl, BOOL Inherited, BYTE NewFlags, PDWORD GrantMasks)
{
    PACCESS_ALLOWED_ACE Ace;
    DWORD i;

    for (i = 0; OldDacl != NULL && i < OldDacl->AceCount; i++)
    {
        if (!GetAce(OldDacl, i, (PVOID*)&Ace))
            return GetLastError();
        if (((Ace->Header.AceFlags & INHERITED_ACE) != 0) != Inherited)
            continue;
        if (IsAceReplaced(Ace, NewFlags, GrantMasks))
            continue;
        if (!AddAce(NewDacl, NewDacl->AclRevision, MAXDWORD, Ace, Ace->Header.AceSize))
            return GetLastError();
    }
    return ERROR_SUCCESS;
}

/* Makes the new list. OldDacl is NULL if the old list is not to be edited. */
static DWORD
BuildDacl(PACL OldDacl, BOOL IsDirectory, PACL *Dacl)
{
    BYTE Flags = IsDirectory ? (CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE) : 0;
    DWORD Size = sizeof(ACL), Revision = ACL_REVISION, Error = ERROR_SUCCESS, i;
    PDWORD GrantMasks;
    PACL NewDacl;

    if (OldDacl != NULL)
    {
        Size += OldDacl->AclSize;
        Revision = OldDacl->AclRevision;
    }
    for (i = 0; i < ChangeCount; i++)
        Size += FIELD_OFFSET(ACCESS_ALLOWED_ACE, SidStart) + GetLengthSid(Changes[i].Sid);
    Size = (Size + sizeof(DWORD) - 1) & ~(sizeof(DWORD) - 1);
    if (Size > MAXWORD)
        return ERROR_INVALID_ACL;

    NewDacl = LocalAlloc(LMEM_FIXED, Size);
    GrantMasks = LocalAlloc(LPTR, ChangeCount * sizeof(DWORD));
    if (NewDacl == NULL || GrantMasks == NULL)
        Error = ERROR_NOT_ENOUGH_MEMORY;
    else if (!InitializeAcl(NewDacl, Size, Revision))
        Error = GetLastError();

    /* First what is denied, then what is allowed, then what is inherited */
    for (i = 0; Error == ERROR_SUCCESS && i < ChangeCount; i++)
    {
        if (Changes[i].Deny &&
            !AddAccessDeniedAceEx(NewDacl, Revision, Flags, Changes[i].Mask, Changes[i].Sid))
        {
            Error = GetLastError();
        }
    }
    if (Error == ERROR_SUCCESS)
        Error = CopyAces(NewDacl, OldDacl, FALSE, Flags, GrantMasks);
    for (i = 0; Error == ERROR_SUCCESS && i < ChangeCount; i++)
    {
        if (!Changes[i].Deny && Changes[i].Option != _T('R') &&
            !AddAccessAllowedAceEx(NewDacl, Revision, Flags,
                                   Changes[i].Mask | GrantMasks[i], Changes[i].Sid))
        {
            Error = GetLastError();
        }
    }
    if (Error == ERROR_SUCCESS)
        Error = CopyAces(NewDacl, OldDacl, TRUE, Flags, GrantMasks);

    LocalFree(GrantMasks);
    if (Error != ERROR_SUCCESS)
    {
        LocalFree(NewDacl);
        NewDacl = NULL;
    }
    *Dacl = NewDacl;
    return Error;
}

static DWORD
ChangeFileDacl(LPTSTR FileName, BOOL IsDirectory)
{
    PSECURITY_DESCRIPTOR OldDescriptor = NULL;
    SECURITY_DESCRIPTOR Descriptor;
    PACL OldDacl = NULL, NewDacl = NULL;
    BOOL Present, Defaulted;
    DWORD Size = 0, Error = ERROR_SUCCESS;

    if (OptionE)
    {
        if (!GetFileSecurity(FileName, DACL_SECURITY_INFORMATION, NULL, 0, &Size) &&
            GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        {
            return GetLastError();
        }

        OldDescriptor = LocalAlloc(LMEM_FIXED, Size);
        if (OldDescriptor == NULL)
            return ERROR_NOT_ENOUGH_MEMORY;

        if (!GetFileSecurity(FileName, DACL_SECURITY_INFORMATION, OldDescriptor, Size, &Size) ||
            !GetSecurityDescriptorDacl(OldDescriptor, &Present, &OldDacl, &Defaulted))
        {
            Error = GetLastError();
        }
        else if (!Present)
        {
            OldDacl = NULL;
        }
    }

    if (Error == ERROR_SUCCESS)
        Error = BuildDacl(OldDacl, IsDirectory, &NewDacl);

    if (Error == ERROR_SUCCESS &&
        (!InitializeSecurityDescriptor(&Descriptor, SECURITY_DESCRIPTOR_REVISION) ||
         !SetSecurityDescriptorDacl(&Descriptor, TRUE, NewDacl, FALSE) ||
         !SetFileSecurity(FileName, DACL_SECURITY_INFORMATION, &Descriptor)))
    {
        Error = GetLastError();
    }

    LocalFree(NewDacl);
    LocalFree(OldDescriptor);
    return Error;
}

/* Shows or changes the list of one file. Returns an error if cacls is to stop. */
static DWORD
ProcessFile(LPTSTR FileName, BOOL IsDirectory)
{
    DWORD Error = ERROR_SUCCESS;

    if (ChangeCount != 0)
    {
        Error = ChangeFileDacl(FileName, IsDirectory);
        if (Error == ERROR_SUCCESS)
            ConResPrintf(StdOut, IsDirectory ? IDS_PROCESSED_DIR : IDS_PROCESSED_FILE, FileName);
    }
    else if (PrintFileDacl(FileName))
    {
        ConPuts(StdOut, L"\n");
    }
    else
    {
        Error = GetLastError();
    }

    if (Error != ERROR_SUCCESS)
    {
        ConPrintf(StdErr, L"%s: ", FileName);
        PrintError(Error);
        ExitCode = Error;
        if (Error == ERROR_ACCESS_DENIED && OptionC)
            Error = ERROR_SUCCESS;
    }
    return Error;
}

/*
 * Directory ends with a backslash, or is empty for the current directory. With
 * /T, the files are also searched for in all directories below.
 */
static DWORD
ProcessDirectory(LPCTSTR Directory, LPCTSTR Pattern, PBOOL Found)
{
    WIN32_FIND_DATA FindData;
    LPTSTR Path;
    HANDLE hFind;
    DWORD Error = ERROR_SUCCESS;
    BOOL IsDirectory;
    int Pass;

    Path = LocalAlloc(LMEM_FIXED, MAX_PATH_LENGTH * sizeof(TCHAR));
    if (Path == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    /* The matching files first, then the directories */
    for (Pass = 0; Error == ERROR_SUCCESS && Pass < (OptionT ? 2 : 1); Pass++)
    {
        if (FAILED(StringCchPrintf(Path, MAX_PATH_LENGTH, _T("%s%s"),
                                   Directory, Pass == 0 ? Pattern : _T("*"))))
        {
            Error = ERROR_FILENAME_EXCED_RANGE;
            break;
        }

        hFind = FindFirstFile(Path, &FindData);
        if (hFind == INVALID_HANDLE_VALUE)
        {
            Error = GetLastError();
            if (Error == ERROR_FILE_NOT_FOUND ||
                (Error == ERROR_ACCESS_DENIED && OptionC))
            {
                Error = ERROR_SUCCESS;
            }
            continue;
        }

        do
        {
            if (_tcscmp(FindData.cFileName, _T(".")) == 0 ||
                _tcscmp(FindData.cFileName, _T("..")) == 0)
            {
                continue;
            }

            IsDirectory = (FindData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (Pass == 1 &&
                (!IsDirectory || (FindData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)))
            {
                continue;
            }

            if (FAILED(StringCchPrintf(Path, MAX_PATH_LENGTH, _T("%s%s%s"), Directory,
                                       FindData.cFileName, Pass == 0 ? _T("") : _T("\\"))))
            {
                Error = ERROR_FILENAME_EXCED_RANGE;
            }
            else if (Pass == 0)
            {
                *Found = TRUE;
                Error = ProcessFile(Path, IsDirectory);
            }
            else
            {
                Error = ProcessDirectory(Path, Pattern, Found);
            }
        } while (Error == ERROR_SUCCESS && FindNextFile(hFind, &FindData));

        if (Error == ERROR_SUCCESS && GetLastError() != ERROR_NO_MORE_FILES)
            Error = GetLastError();
        FindClose(hFind);
    }

    LocalFree(Path);
    return Error;
}

static DWORD
ProcessFiles(LPCTSTR Files)
{
    TCHAR FullPath[MAX_PATH], Directory[MAX_PATH + 1];
    LPTSTR Pattern;
    DWORD Attributes, Error;
    SIZE_T Length;
    BOOL Found = FALSE;

    Length = GetFullPathName(Files, ARRAYSIZE(FullPath), FullPath, &Pattern);
    if (Length == 0)
        return GetLastError();
    if (Length >= ARRAYSIZE(FullPath))
        return ERROR_FILENAME_EXCED_RANGE;

    if (_tcspbrk(Files, _T("*?")) == NULL)
    {
        Attributes = GetFileAttributes(FullPath);
        if (Attributes != INVALID_FILE_ATTRIBUTES &&
            (!OptionT || (Attributes & FILE_ATTRIBUTE_DIRECTORY)))
        {
            Error = ProcessFile(FullPath, (Attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            if (Error != ERROR_SUCCESS || !OptionT)
                return Error;

            /* All that is in this directory */
            _tcscpy(Directory, FullPath);
            if (Directory[Length - 1] != _T('\\'))
                _tcscat(Directory, _T("\\"));
            return ProcessDirectory(Directory, _T("*"), &Found);
        }
        if (Attributes == INVALID_FILE_ATTRIBUTES && !OptionT)
        {
            return GetLastError();
        }
    }

    if (Pattern == NULL)
        return ERROR_INVALID_NAME;
    Length = Pattern - FullPath;
    CopyMemory(Directory, FullPath, Length * sizeof(TCHAR));
    Directory[Length] = _T('\0');

    Error = ProcessDirectory(Directory, Pattern, &Found);
    if (Error == ERROR_SUCCESS && !Found)
        Error = ERROR_FILE_NOT_FOUND;
    return Error;
}

int _tmain(int argc, TCHAR *argv[])
{
    static const struct
    {
        LPCTSTR Name;
        TCHAR Option;
    }
    UserOptions[] =
    {
        { _T("/G"), _T('G') },
        { _T("/R"), _T('R') },
        { _T("/P"), _T('P') },
        { _T("/D"), _T('D') },
    };
    TCHAR Answer[16];
    DWORD Error = ERROR_SUCCESS;
    ULONG n;
    INT i;

    /* Initialize the Console Standard Streams */
    ConInitStdStreams();

    if (argc <= 1 || _tcscmp(argv[1], _T("/?")) == 0)
    {
        ConResPuts(StdOut, IDS_HELP);
        return 0;
    }

    Changes = LocalAlloc(LMEM_FIXED, argc * sizeof(*Changes));
    if (Changes == NULL)
    {
        PrintError(ERROR_NOT_ENOUGH_MEMORY);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    /*
     * parse command line options
     */
    for (i = 2; i < argc && Error == ERROR_SUCCESS; i++)
    {
        if (_tcsicmp(argv[i], _T("/T")) == 0)
        {
            OptionT = TRUE;
        }
        else if (_tcsicmp(argv[i], _T("/E")) == 0)
        {
            OptionE = TRUE;
        }
        else if (_tcsicmp(argv[i], _T("/C")) == 0)
        {
            OptionC = TRUE;
        }
        else
        {
            for (n = 0; n < ARRAYSIZE(UserOptions); n++)
            {
                if (_tcsicmp(argv[i], UserOptions[n].Name) == 0)
                    break;
            }
            if (n < ARRAYSIZE(UserOptions))
                Error = ParseUsers(argc, argv, &i, UserOptions[n].Option);
            else
                Error = ERROR_INVALID_PARAMETER;
        }
    }

    /* /R is only valid with /E */
    for (n = 0; n < ChangeCount && !OptionE; n++)
    {
        if (Changes[n].Option == _T('R'))
            Error = ERROR_INVALID_PARAMETER;
    }

    if (Error != ERROR_SUCCESS)
    {
        PrintError(Error);
        if (Error == ERROR_INVALID_PARAMETER)
            ConResPuts(StdOut, IDS_HELP);
        return Error;
    }

    /* Without /E, the old list is lost */
    if (ChangeCount != 0 && !OptionE)
    {
        ConResPuts(StdOut, IDS_ARE_YOU_SURE);
        if (_fgetts(Answer, ARRAYSIZE(Answer), stdin) == NULL ||
            (Answer[0] != _T('Y') && Answer[0] != _T('y')))
        {
            return ERROR_CANCELLED;
        }
    }

    Error = ProcessFiles(argv[1]);
    if (Error != ERROR_SUCCESS)
    {
        /* ProcessFile has already shown its own */
        if (ExitCode != Error)
            PrintError(Error);
        ExitCode = Error;
    }
    return ExitCode;
}
