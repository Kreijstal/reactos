/*
 * PROJECT:     ReactOS Server Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     SMB2/3 file server engine (the part srv2.sys does on Windows)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * The wire protocol (negotiate, SPNEGO/NTLMSSP, signing, compounding,
 * credits) is libsmb2's server side.  This file maps the SMB2 commands onto
 * the NT native file API.  Each request runs impersonating the client's
 * network logon token, so the file systems do the access checks, as they
 * do for srv2.sys.  SMB2 information levels are the NT information
 * classes, so info buffers travel in both directions without conversion
 * (libsmb2 passthrough mode).
 */

#include "smbsrv.h"
#include "libsmb2-private.h"

#define SMBSRV_MAX_TREES    64
#define SMBSRV_MAX_OPENS    2048
#define SMBSRV_MAX_IO       (1024 * 1024)

#define STYPE_DISKTREE_  0
#define STYPE_IPC_       3
#define STYPE_MASK_      0x000000FF

#ifndef FSCTL_PIPE_TRANSCEIVE
#define FSCTL_PIPE_TRANSCEIVE 0x0011C017
#endif
#ifndef FSCTL_PIPE_WAIT
#define FSCTL_PIPE_WAIT 0x00110018
#endif
#define SMBSRV_FSCTL_DFS_GET_REFERRALS      0x00060194
#define SMBSRV_FSCTL_DFS_GET_REFERRALS_EX   0x000601B0
#define SMBSRV_IOCTL_IS_FSCTL               0x00000001
#define SMBSRV_LOCKFLAG_EXCLUSIVE           0x00000002
#define SMBSRV_LOCKFLAG_UNLOCK              0x00000004

typedef struct _SMBSRV_TREE
{
    BOOL InUse;
    BOOL IsPipe;
    uint32_t TreeId;
    HANDLE Root;
} SMBSRV_TREE, *PSMBSRV_TREE;

typedef struct _SMBSRV_OPEN
{
    BOOL InUse;
    BOOL IsDirectory;
    BOOL IsPipe;
    uint32_t TreeId;
    uint64_t Volatile;
    HANDLE Handle;
} SMBSRV_OPEN, *PSMBSRV_OPEN;

typedef struct _SMBSRV_CONN
{
    HANDLE Token;
    BOOL IsAdmin;
    BOOL IsNull;            /* anonymous (null) session */
    uint32_t NextTreeId;
    uint32_t LastTreeId;
    uint64_t NextVolatile;
    BOOL HaveLastFileId;
    smb2_file_id LastFileId;
    SMBSRV_TREE Trees[SMBSRV_MAX_TREES];
    SMBSRV_OPEN Opens[SMBSRV_MAX_OPENS];
} SMBSRV_CONN, *PSMBSRV_CONN;

static struct smb2_server SmbServer;
static HANDLE SmbServerThread;

/* HELPERS ******************************************************************/

static PSMBSRV_CONN
SrvConn(struct smb2_context *smb2)
{
    return (PSMBSRV_CONN)smb2_get_opaque(smb2);
}

static void
SrvQueue(struct smb2_context *smb2, struct smb2_pdu *pdu, NTSTATUS Status)
{
    if (pdu == NULL)
        return;
    if (Status != STATUS_SUCCESS)
        pdu->header.status = (uint32_t)Status;
    smb2_set_pdu_message_id(smb2, pdu, smb2->message_id);
    smb2_queue_pdu(smb2, pdu);
}

/* Reply with an error that carries ErrorData (MS-SMB2 2.2.2) */
static void
SrvQueueError(struct smb2_context *smb2, uint8_t Command, NTSTATUS Status,
              void *Data, uint32_t Length)
{
    struct smb2_error_reply err;

    memset(&err, 0, sizeof(err));
    err.byte_count = Length;
    err.error_data = Data;
    SrvQueue(smb2, smb2_cmd_error_reply_async(smb2, &err, Command, (int)Status, NULL, NULL),
             STATUS_SUCCESS);
}

static BOOL
SrvImpersonate(PSMBSRV_CONN Conn)
{
    if (Conn->Token == NULL)
        return TRUE;
    return ImpersonateLoggedOnUser(Conn->Token);
}

static void
SrvRevert(PSMBSRV_CONN Conn)
{
    if (Conn->Token != NULL)
        RevertToSelf();
}

static PSMBSRV_TREE
SrvFindTree(PSMBSRV_CONN Conn, uint32_t TreeId)
{
    ULONG i;

    for (i = 0; i < SMBSRV_MAX_TREES; i++)
    {
        if (Conn->Trees[i].InUse && Conn->Trees[i].TreeId == TreeId)
            return &Conn->Trees[i];
    }
    return NULL;
}

/* The tree of the request being processed; a related compound request
 * inherits it from the previous one (MS-SMB2 3.3.5.2.7.2). */
static PSMBSRV_TREE
SrvCurrentTree(struct smb2_context *smb2, PSMBSRV_CONN Conn)
{
    if (!(smb2->hdr.flags & SMB2_FLAGS_RELATED_OPERATIONS))
        Conn->LastTreeId = smb2->hdr.sync.tree_id;
    return SrvFindTree(Conn, Conn->LastTreeId);
}

static void
SrvMakeFileId(PSMBSRV_CONN Conn, ULONG Index, smb2_file_id FileId)
{
    uint64_t Persistent = Index;
    uint64_t Volatile = Conn->Opens[Index].Volatile;

    memcpy(&FileId[0], &Persistent, 8);
    memcpy(&FileId[8], &Volatile, 8);
}

static PSMBSRV_OPEN
SrvFindOpen(struct smb2_context *smb2, PSMBSRV_CONN Conn, const smb2_file_id FileId)
{
    static const uint8_t Related[SMB2_FD_SIZE] =
        { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
          0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    uint64_t Persistent, Volatile;
    const uint8_t *Id = FileId;
    PSMBSRV_OPEN Open;

    if (!memcmp(Id, Related, SMB2_FD_SIZE))
    {
        if (!(smb2->hdr.flags & SMB2_FLAGS_RELATED_OPERATIONS) || !Conn->HaveLastFileId)
            return NULL;
        Id = Conn->LastFileId;
    }

    memcpy(&Persistent, &Id[0], 8);
    memcpy(&Volatile, &Id[8], 8);
    if (Persistent >= SMBSRV_MAX_OPENS)
        return NULL;
    Open = &Conn->Opens[Persistent];
    if (!Open->InUse || Open->Volatile != Volatile)
        return NULL;
    return Open;
}

static void
SrvCloseOpen(PSMBSRV_OPEN Open)
{
    if (Open->InUse)
    {
        NtClose(Open->Handle);
        Open->InUse = FALSE;
        Open->Handle = NULL;
    }
}

static void
SrvCloseTree(PSMBSRV_CONN Conn, PSMBSRV_TREE Tree)
{
    ULONG i;

    for (i = 0; i < SMBSRV_MAX_OPENS; i++)
    {
        if (Conn->Opens[i].InUse && Conn->Opens[i].TreeId == Tree->TreeId)
            SrvCloseOpen(&Conn->Opens[i]);
    }
    if (Tree->Root != NULL)
        NtClose(Tree->Root);
    Tree->Root = NULL;
    Tree->InUse = FALSE;
}

static void
SrvCloseAll(PSMBSRV_CONN Conn)
{
    ULONG i;

    for (i = 0; i < SMBSRV_MAX_TREES; i++)
    {
        if (Conn->Trees[i].InUse)
            SrvCloseTree(Conn, &Conn->Trees[i]);
    }
    if (Conn->Token != NULL)
    {
        CloseHandle(Conn->Token);
        Conn->Token = NULL;
    }
    Conn->IsAdmin = FALSE;
}

/* UTF-8 (as libsmb2 hands names over) to a counted UTF-16 string */
static PWSTR
SrvUtf8ToWide(const char *Utf8, PUSHORT ByteLength)
{
    int Chars;
    PWSTR Wide;

    *ByteLength = 0;
    if (Utf8 == NULL || Utf8[0] == '\0')
        return NULL;
    Chars = MultiByteToWideChar(CP_UTF8, 0, Utf8, -1, NULL, 0);
    if (Chars <= 0 || Chars > 32767)
        return NULL;
    Wide = malloc(Chars * sizeof(WCHAR));
    if (Wide == NULL)
        return NULL;
    MultiByteToWideChar(CP_UTF8, 0, Utf8, -1, Wide, Chars);
    *ByteLength = (USHORT)((Chars - 1) * sizeof(WCHAR));
    return Wide;
}

/* A share-relative path must not climb out of the share */
static BOOL
SrvIsSafePath(PCWSTR Path, ULONG Chars)
{
    ULONG Start = 0, i;

    if (Chars > 0 && Path[0] == L'\\')
        return FALSE;
    for (i = 0; i <= Chars; i++)
    {
        if (i == Chars || Path[i] == L'\\')
        {
            ULONG Len = i - Start;

            if (Len == 0 && i != Chars)
                return FALSE;
            if ((Len == 1 && Path[Start] == L'.') ||
                (Len == 2 && Path[Start] == L'.' && Path[Start + 1] == L'.'))
            {
                return FALSE;
            }
            Start = i + 1;
        }
        else if (Path[i] == L'/')
        {
            return FALSE;
        }
    }
    return TRUE;
}

static void
SrvFillNetworkOpen(HANDLE Handle, FILE_NETWORK_OPEN_INFORMATION *Info)
{
    IO_STATUS_BLOCK Iosb;

    memset(Info, 0, sizeof(*Info));
    if (!NT_SUCCESS(NtQueryInformationFile(Handle, &Iosb, Info, sizeof(*Info),
                                           FileNetworkOpenInformation)))
    {
        memset(Info, 0, sizeof(*Info));
        Info->FileAttributes = FILE_ATTRIBUTE_NORMAL;
    }
}

/* CONNECTION / SESSION *****************************************************/

static void
SrvOnConnection(struct smb2_context *smb2, void *cb_data)
{
    PSMBSRV_CONN Conn;

    Conn = calloc(1, sizeof(*Conn));
    if (Conn == NULL)
    {
        smb2_close_context(smb2);
        return;
    }
    Conn->NextTreeId = 1;
    Conn->NextVolatile = 1;
    smb2_set_opaque(smb2, Conn);
    smb2_set_passthrough(smb2, 1);
    SMBSRV_TRACE("smbsrv: new connection\n");
}

static int
SrvDestruction(struct smb2_server *srvr, struct smb2_context *smb2)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);

    if (Conn != NULL)
    {
        SrvCloseAll(Conn);
        free(Conn);
        smb2_set_opaque(smb2, NULL);
    }
    SMBSRV_TRACE("smbsrv: connection closed (%s)\n", smb2_get_error(smb2));
    return 0;
}

static int
SrvChallenge(struct smb2_server *srvr, struct smb2_context *smb2, uint8_t Challenge[8])
{
    return SmbAuthChallenge(Challenge);
}

static int
SrvAuthenticate(struct smb2_server *srvr, struct smb2_context *smb2,
                const char *User, const char *Domain, const char *Workstation,
                const uint8_t Challenge[8],
                const uint8_t *LmResponse, uint32_t LmLength,
                const uint8_t *NtResponse, uint32_t NtLength,
                uint8_t SessionKey[16])
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    HANDLE Token = NULL;
    NTSTATUS Status;

    if (Conn == NULL)
        return -1;

    if (User[0] == '\0' && NtLength == 0 && LmLength <= 1)
    {
        /* A null session runs as ANONYMOUS LOGON and has no session key */
        Status = SmbAuthAnonymous(&Token);
        memset(SessionKey, 0, 16);
        if (NT_SUCCESS(Status))
        {
            SrvCloseAll(Conn);
            Conn->Token = Token;
            Conn->IsNull = TRUE;
        }
        SMBSRV_TRACE("smbsrv: null session: 0x%08lx\n", (unsigned long)Status);
        return NT_SUCCESS(Status) ? 0 : -1;
    }

    Status = SmbAuthNetworkLogon(User, Domain, Workstation, Challenge,
                                 LmResponse, LmLength, NtResponse, NtLength,
                                 SessionKey, &Token);
    SMBSRV_TRACE("smbsrv: logon %s\\%s: 0x%08lx\n", Domain, User, (unsigned long)Status);
    if (!NT_SUCCESS(Status))
        return -1;

    SrvCloseAll(Conn);
    Conn->Token = Token;
    Conn->IsNull = FALSE;
    return 0;
}

#ifdef SMBSRV_HOST_TEST
static int
SrvAuthorizeUser(struct smb2_server *srvr, struct smb2_context *smb2,
                 const char *user, const char *domain, const char *workstation)
{
    const char *Password = getenv("SMBSRV_TEST_PASSWORD");

    if (Password == NULL)
        return -1;
    smb2_set_password(smb2, Password);
    return 0;
}
#endif

static int
SrvSessionEstablished(struct smb2_server *srvr, struct smb2_context *smb2)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PSID AdminsSid = NULL;
    HANDLE Impersonation = NULL;
    BOOL IsMember = FALSE;

    if (Conn == NULL)
        return -1;

    if (Conn->Token == NULL)
    {
        /* host test harness: no LSA, the test password stands in */
        Conn->IsAdmin = TRUE;
        return 0;
    }

    if (AllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &AdminsSid) &&
        DuplicateToken(Conn->Token, SecurityIdentification, &Impersonation) &&
        CheckTokenMembership(Impersonation, AdminsSid, &IsMember))
    {
        Conn->IsAdmin = IsMember;
    }
    if (Impersonation != NULL)
        CloseHandle(Impersonation);
    if (AdminsSid != NULL)
        FreeSid(AdminsSid);
    return 0;
}

static int
SrvLogoff(struct smb2_server *srvr, struct smb2_context *smb2)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);

    if (Conn != NULL)
        SrvCloseAll(Conn);
    return 0;
}

/* TREE CONNECT *************************************************************/

static NTSTATUS
SrvOpenShareRoot(PSMBSRV_CONN Conn, PCWSTR Path, PHANDLE Root)
{
    WCHAR NtPath[MAX_PATH + 8];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    if (_snwprintf(NtPath, MAX_PATH + 8, L"\\??\\%ls", Path) < 0)
        return STATUS_OBJECT_PATH_NOT_FOUND;
    NtPath[MAX_PATH + 7] = UNICODE_NULL;
    Name.Buffer = NtPath;
    Name.Length = (USHORT)(wcslen(NtPath) * sizeof(WCHAR));
    Name.MaximumLength = Name.Length;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);

    if (!SrvImpersonate(Conn))
        return STATUS_ACCESS_DENIED;
    Status = NtOpenFile(Root, FILE_LIST_DIRECTORY | FILE_TRAVERSE | SYNCHRONIZE,
                        &Attributes, &Iosb,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    SrvRevert(Conn);
    return Status;
}

static int
SrvTreeConnect(struct smb2_server *srvr, struct smb2_context *smb2,
               struct smb2_tree_connect_request *req,
               struct smb2_tree_connect_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    SMBSRV_SHARE Share;
    WCHAR ShareName[SMBSRV_MAX_SHARE_NAME + 1];
    PSMBSRV_TREE Tree = NULL;
    ULONG Chars, Start, i;
    HANDLE Root = NULL;
    NTSTATUS Status;
    BOOL IsPipe;

    if (Conn == NULL || req->path == NULL)
        return (int)STATUS_INVALID_PARAMETER;

    /* \\server\share */
    Chars = req->path_length / sizeof(WCHAR);
    for (Start = Chars; Start > 0 && req->path[Start - 1] != L'\\'; Start--)
        ;
    if (Chars - Start == 0 || Chars - Start > SMBSRV_MAX_SHARE_NAME)
        return (int)STATUS_BAD_NETWORK_NAME;
    for (i = Start; i < Chars; i++)
        ShareName[i - Start] = req->path[i];
    ShareName[Chars - Start] = UNICODE_NULL;

    if (!ShareDbLookup(ShareName, &Share))
    {
        SMBSRV_TRACE("smbsrv: no share %ls\n", ShareName);
        return (int)STATUS_BAD_NETWORK_NAME;
    }

    IsPipe = ((Share.Type & STYPE_MASK_) == STYPE_IPC_);
    if (!IsPipe && (Share.Type & STYPE_MASK_) != STYPE_DISKTREE_)
        return (int)STATUS_BAD_DEVICE_TYPE;

    /* The administrative disk shares are for administrators only */
    if (!IsPipe && Share.Special && !Conn->IsAdmin)
        return (int)STATUS_ACCESS_DENIED;

    /* A null session reaches IPC$ and the NullSessionShares only
     * (RestrictNullSessAccess, on by default) */
    if (Conn->IsNull && !IsPipe && !ShareDbIsNullSessionShare(ShareName))
        return (int)STATUS_ACCESS_DENIED;

    for (i = 0; i < SMBSRV_MAX_TREES; i++)
    {
        if (!Conn->Trees[i].InUse)
        {
            Tree = &Conn->Trees[i];
            break;
        }
    }
    if (Tree == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    if (!IsPipe)
    {
        Status = SrvOpenShareRoot(Conn, Share.Path, &Root);
        if (!NT_SUCCESS(Status))
        {
            SMBSRV_TRACE("smbsrv: share %ls root %ls: 0x%08lx\n", ShareName, Share.Path,
                         (unsigned long)Status);
            return (int)(Status == STATUS_ACCESS_DENIED ? STATUS_ACCESS_DENIED
                                                       : STATUS_BAD_NETWORK_NAME);
        }
    }

    Tree->InUse = TRUE;
    Tree->IsPipe = IsPipe;
    Tree->Root = Root;
    Tree->TreeId = Conn->NextTreeId++;

    memset(rep, 0, sizeof(*rep));
    rep->share_type = IsPipe ? SMB2_SHARE_TYPE_PIPE : SMB2_SHARE_TYPE_DISK;
    rep->share_flags = IsPipe ? SMB2_SHAREFLAG_NO_CACHING : SMB2_SHAREFLAG_MANUAL_CACHING;
    rep->capabilities = 0;
    rep->maximal_access = Conn->IsAdmin ? FILE_ALL_ACCESS
                                        : (FILE_GENERIC_READ | FILE_GENERIC_WRITE |
                                           FILE_GENERIC_EXECUTE | DELETE);

    SrvQueue(smb2, smb2_cmd_tree_connect_reply_async(smb2, rep, Tree->TreeId, NULL, NULL),
             STATUS_SUCCESS);
    SMBSRV_TRACE("smbsrv: tree %u -> %ls\n", Tree->TreeId, ShareName);
    return 1;
}

static int
SrvTreeDisconnect(struct smb2_server *srvr, struct smb2_context *smb2, const uint32_t tree_id)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_TREE Tree;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Tree = SrvFindTree(Conn, smb2->hdr.sync.tree_id);
    if (Tree == NULL)
        return (int)STATUS_NETWORK_NAME_DELETED;
    SrvCloseTree(Conn, Tree);
    return 0;
}

/* CREATE / CLOSE ***********************************************************/

static int
SrvCreate(struct smb2_server *srvr, struct smb2_context *smb2,
          struct smb2_create_request *req, struct smb2_create_reply *rep)
{
    static const WCHAR PipePrefix[] = L"\\Device\\NamedPipe\\";
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_TREE Tree;
    PSMBSRV_OPEN Open = NULL;
    FILE_NETWORK_OPEN_INFORMATION Info;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    PWSTR Wide, PipeName = NULL;
    USHORT WideLength;
    ULONG Options, Index;
    HANDLE Handle;
    NTSTATUS Status;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Tree = SrvCurrentTree(smb2, Conn);
    if (Tree == NULL)
        return (int)STATUS_NETWORK_NAME_DELETED;

    for (Index = 0; Index < SMBSRV_MAX_OPENS; Index++)
    {
        if (!Conn->Opens[Index].InUse)
        {
            Open = &Conn->Opens[Index];
            break;
        }
    }
    if (Open == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    Wide = SrvUtf8ToWide(req->name, &WideLength);
    if (req->name != NULL && req->name[0] != '\0' && Wide == NULL)
        return (int)STATUS_OBJECT_NAME_INVALID;

    if (Tree->IsPipe)
    {
        SIZE_T Bytes;

        if (Wide == NULL)
            return (int)STATUS_OBJECT_NAME_INVALID;
        Bytes = sizeof(PipePrefix) + WideLength;
        PipeName = malloc(Bytes);
        if (PipeName == NULL)
        {
            free(Wide);
            return (int)STATUS_INSUFFICIENT_RESOURCES;
        }
        memcpy(PipeName, PipePrefix, sizeof(PipePrefix) - sizeof(WCHAR));
        memcpy((PBYTE)PipeName + sizeof(PipePrefix) - sizeof(WCHAR), Wide, WideLength);
        Name.Buffer = PipeName;
        Name.Length = (USHORT)(sizeof(PipePrefix) - sizeof(WCHAR) + WideLength);
        Name.MaximumLength = Name.Length;
        InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    }
    else
    {
        if (Wide != NULL && !SrvIsSafePath(Wide, WideLength / sizeof(WCHAR)))
        {
            free(Wide);
            return (int)STATUS_OBJECT_NAME_INVALID;
        }
        Name.Buffer = Wide;
        Name.Length = WideLength;
        Name.MaximumLength = WideLength;
        InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, Tree->Root, NULL);
    }

    /* All I/O is synchronous on the server side */
    Options = req->create_options & ~(FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT |
                                      FILE_OPEN_BY_FILE_ID | FILE_OPEN_FOR_BACKUP_INTENT);
    Options |= FILE_SYNCHRONOUS_IO_NONALERT;

    if (!SrvImpersonate(Conn))
    {
        free(Wide);
        free(PipeName);
        return (int)STATUS_ACCESS_DENIED;
    }
    Status = NtCreateFile(&Handle,
                          req->desired_access | SYNCHRONIZE,
                          &Attributes,
                          &Iosb,
                          NULL,
                          req->file_attributes,
                          req->share_access,
                          req->create_disposition,
                          Options,
                          NULL,
                          0);
    SrvRevert(Conn);
    SMBSRV_TRACE("smbsrv: create '%s' acc %08x disp %u opt %08x: 0x%08lx\n",
                 req->name ? req->name : "", req->desired_access, req->create_disposition,
                 (unsigned)Options, (unsigned long)Status);
    free(Wide);
    free(PipeName);
    if (!NT_SUCCESS(Status))
        return (int)Status;

    Open->InUse = TRUE;
    Open->Handle = Handle;
    Open->TreeId = Tree->TreeId;
    Open->IsPipe = Tree->IsPipe;
    Open->Volatile = Conn->NextVolatile++;

    if (Tree->IsPipe)
    {
        FILE_PIPE_INFORMATION PipeInfo;

        /* The SMB client reads whole messages and transceives, both of
         * which need the server end of the pipe in message read mode. */
        PipeInfo.ReadMode = FILE_PIPE_MESSAGE_MODE;
        PipeInfo.CompletionMode = FILE_PIPE_QUEUE_OPERATION;
        Status = NtSetInformationFile(Handle, &Iosb, &PipeInfo, sizeof(PipeInfo),
                                      FilePipeInformation);
        if (!NT_SUCCESS(Status))
            SMBSRV_TRACE("smbsrv: pipe read mode: 0x%08lx\n", (unsigned long)Status);
    }

    SrvFillNetworkOpen(Handle, &Info);
    Open->IsDirectory = !Tree->IsPipe && (Info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY);

    memset(rep, 0, sizeof(*rep));
    rep->oplock_level = SMB2_OPLOCK_LEVEL_NONE;
    rep->create_action = (uint32_t)Iosb.Information;
    rep->creation_time = Info.CreationTime.QuadPart;
    rep->last_access_time = Info.LastAccessTime.QuadPart;
    rep->last_write_time = Info.LastWriteTime.QuadPart;
    rep->change_time = Info.ChangeTime.QuadPart;
    rep->allocation_size = Info.AllocationSize.QuadPart;
    rep->end_of_file = Info.EndOfFile.QuadPart;
    rep->file_attributes = Info.FileAttributes;
    SrvMakeFileId(Conn, Index, rep->file_id);

    memcpy(Conn->LastFileId, rep->file_id, SMB2_FD_SIZE);
    Conn->HaveLastFileId = TRUE;
    return 0;
}

static int
SrvClose(struct smb2_server *srvr, struct smb2_context *smb2,
         struct smb2_close_request *req, struct smb2_close_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    FILE_NETWORK_OPEN_INFORMATION Info;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;

    memset(rep, 0, sizeof(*rep));
    if (req->flags & SMB2_CLOSE_FLAG_POSTQUERY_ATTRIB)
    {
        SrvFillNetworkOpen(Open->Handle, &Info);
        rep->flags = SMB2_CLOSE_FLAG_POSTQUERY_ATTRIB;
        rep->creation_time = Info.CreationTime.QuadPart;
        rep->last_access_time = Info.LastAccessTime.QuadPart;
        rep->last_write_time = Info.LastWriteTime.QuadPart;
        rep->change_time = Info.ChangeTime.QuadPart;
        rep->allocation_size = Info.AllocationSize.QuadPart;
        rep->end_of_file = Info.EndOfFile.QuadPart;
        rep->file_attributes = Info.FileAttributes;
    }

    /* A delete-on-close is decided by the user's rights at open time */
    SrvImpersonate(Conn);
    SrvCloseOpen(Open);
    SrvRevert(Conn);
    return 0;
}

static int
SrvFlush(struct smb2_server *srvr, struct smb2_context *smb2, struct smb2_flush_request *req)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;
    if (Open->IsDirectory)
        return 0;
    Status = NtFlushBuffersFile(Open->Handle, &Iosb);
    return NT_SUCCESS(Status) ? 0 : (int)Status;
}

/* READ / WRITE / LOCK ******************************************************/

static int
SrvRead(struct smb2_server *srvr, struct smb2_context *smb2,
        struct smb2_read_request *req, struct smb2_read_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Offset;
    NTSTATUS Status;
    uint8_t *Buffer;
    uint32_t Length;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;
    if (Open->IsDirectory)
        return (int)STATUS_INVALID_DEVICE_REQUEST;

    Length = req->length;
    if (Length > SMBSRV_MAX_IO)
        return (int)STATUS_INVALID_PARAMETER;
    Buffer = malloc(Length ? Length : 1);
    if (Buffer == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    Offset.QuadPart = (LONGLONG)req->offset;
    Iosb.Information = 0;
    Status = NtReadFile(Open->Handle, NULL, NULL, NULL, &Iosb, Buffer, Length,
                        Open->IsPipe ? NULL : &Offset, NULL);
    SMBSRV_TRACE("smbsrv: read %u: 0x%08lx, %lu\n", (unsigned)Length, (unsigned long)Status,
                 (unsigned long)Iosb.Information);
    /* STATUS_BUFFER_OVERFLOW: a pipe message longer than the read, the
     * client reads the rest next */
    if ((!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW) ||
        (Status != STATUS_BUFFER_OVERFLOW && Iosb.Information < req->minimum_count))
    {
        free(Buffer);
        if (NT_SUCCESS(Status))
            Status = STATUS_END_OF_FILE;
        return (int)Status;
    }

    memset(rep, 0, sizeof(*rep));
    rep->data_length = (uint32_t)Iosb.Information;
    rep->data_remaining = 0;
    if (rep->data_length != 0)
    {
        rep->data = Buffer;             /* freed by libsmb2 */
    }
    else
    {
        free(Buffer);
    }
    SrvQueue(smb2, smb2_cmd_read_reply_async(smb2, rep, NULL, NULL), Status);
    return 1;
}

static int
SrvWrite(struct smb2_server *srvr, struct smb2_context *smb2,
         struct smb2_write_request *req, struct smb2_write_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Offset;
    NTSTATUS Status;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;
    if (Open->IsDirectory)
        return (int)STATUS_INVALID_DEVICE_REQUEST;

    Offset.QuadPart = (LONGLONG)req->offset;
    Iosb.Information = 0;
    Status = NtWriteFile(Open->Handle, NULL, NULL, NULL, &Iosb, (PVOID)req->buf, req->length,
                         Open->IsPipe ? NULL : &Offset, NULL);
    SMBSRV_TRACE("smbsrv: write %u: 0x%08lx\n", (unsigned)req->length, (unsigned long)Status);
    if (!NT_SUCCESS(Status))
        return (int)Status;

    memset(rep, 0, sizeof(*rep));
    rep->count = (uint32_t)Iosb.Information;
    return 0;
}

static int
SrvLock(struct smb2_server *srvr, struct smb2_context *smb2, struct smb2_lock_request *req)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    LARGE_INTEGER Offset, Length;
    NTSTATUS Status = STATUS_SUCCESS;
    ULONG i;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;

    for (i = 0; i < req->lock_count && NT_SUCCESS(Status); i++)
    {
        const struct smb2_lock_element *Lock = &req->locks[i];

        Offset.QuadPart = (LONGLONG)Lock->offset;
        Length.QuadPart = (LONGLONG)Lock->length;
        if (Lock->flags & SMBSRV_LOCKFLAG_UNLOCK)
        {
            Status = NtUnlockFile(Open->Handle, &Iosb, &Offset, &Length, 0);
        }
        else
        {
            /* One thread serves every client: a lock that has to wait would
             * stall them all, so a conflicting lock fails at once. */
            Status = NtLockFile(Open->Handle, NULL, NULL, NULL, &Iosb, &Offset, &Length, 0,
                                TRUE, (Lock->flags & SMBSRV_LOCKFLAG_EXCLUSIVE) != 0);
        }
    }
    return NT_SUCCESS(Status) ? 0 : (int)Status;
}

/* IOCTL ********************************************************************/

static int
SrvIoctl(struct smb2_server *srvr, struct smb2_context *smb2,
         struct smb2_ioctl_request *req, struct smb2_ioctl_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    uint8_t *Output;
    uint32_t OutLength;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;

    switch (req->ctl_code)
    {
        case SMBSRV_FSCTL_DFS_GET_REFERRALS:
        case SMBSRV_FSCTL_DFS_GET_REFERRALS_EX:
            /* not a DFS server */
            return (int)STATUS_FS_DRIVER_REQUIRED;

        case FSCTL_PIPE_WAIT:
            /* the pipe servers here are always listening */
            return (int)STATUS_SUCCESS;
    }

    if (!(req->flags & SMBSRV_IOCTL_IS_FSCTL))
        return (int)STATUS_NOT_SUPPORTED;

    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;

    /* Pass through named-pipe FSCTLs on pipes and file-system FSCTLs on
     * files; the server-side SRV_* controls are not supported. */
    if (Open->IsPipe ? (DEVICE_TYPE_FROM_CTL_CODE(req->ctl_code) != FILE_DEVICE_NAMED_PIPE)
                     : (DEVICE_TYPE_FROM_CTL_CODE(req->ctl_code) != FILE_DEVICE_FILE_SYSTEM))
    {
        return (int)STATUS_NOT_SUPPORTED;
    }

    OutLength = req->max_output_response;
    if (OutLength > SMBSRV_MAX_IO)
        OutLength = SMBSRV_MAX_IO;
    Output = malloc(OutLength ? OutLength : 1);
    if (Output == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    Iosb.Information = 0;
    if (!SrvImpersonate(Conn))
    {
        free(Output);
        return (int)STATUS_ACCESS_DENIED;
    }
    Status = NtFsControlFile(Open->Handle, NULL, NULL, NULL, &Iosb, req->ctl_code,
                             req->input, req->input_count, Output, OutLength);
    SrvRevert(Conn);
    SMBSRV_TRACE("smbsrv: fsctl 0x%x in %u out %u: 0x%08lx, %lu\n", (unsigned)req->ctl_code,
                 (unsigned)req->input_count, (unsigned)OutLength, (unsigned long)Status,
                 (unsigned long)Iosb.Information);
    /* STATUS_BUFFER_OVERFLOW carries data (a longer pipe message) */
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
    {
        free(Output);
        return (int)Status;
    }

    memset(rep, 0, sizeof(*rep));
    rep->ctl_code = req->ctl_code;
    memcpy(rep->file_id, req->file_id, SMB2_FD_SIZE);
    rep->output_count = (uint32_t)Iosb.Information;
    rep->output = Output;
    SrvQueue(smb2, smb2_cmd_ioctl_reply_async(smb2, rep, NULL, NULL), Status);
    free(Output);
    return 1;
}

/* DIRECTORY ****************************************************************/

static NTSTATUS
SrvReopenDirectory(PSMBSRV_CONN Conn, PSMBSRV_OPEN Open)
{
    UNICODE_STRING Empty = { 0, 0, NULL };
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    HANDLE Handle;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Empty, 0, Open->Handle, NULL);
    if (!SrvImpersonate(Conn))
        return STATUS_ACCESS_DENIED;
    Status = NtOpenFile(&Handle, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        &Attributes, &Iosb,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    SrvRevert(Conn);
    if (!NT_SUCCESS(Status))
        return Status;
    NtClose(Open->Handle);
    Open->Handle = Handle;
    return STATUS_SUCCESS;
}

static int
SrvQueryDirectory(struct smb2_server *srvr, struct smb2_context *smb2,
                  struct smb2_query_directory_request *req,
                  struct smb2_query_directory_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    UNICODE_STRING Pattern;
    PWSTR Wide;
    USHORT WideLength;
    uint8_t *Buffer;
    uint32_t Length;
    NTSTATUS Status;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;
    if (!Open->IsDirectory)
        return (int)STATUS_INVALID_PARAMETER;

    if (req->flags & SMB2_REOPEN)
    {
        Status = SrvReopenDirectory(Conn, Open);
        if (!NT_SUCCESS(Status))
            return (int)Status;
    }

    Length = req->output_buffer_length;
    if (Length > SMBSRV_MAX_IO)
        Length = SMBSRV_MAX_IO;
    Buffer = malloc(Length ? Length : 1);
    if (Buffer == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    Wide = SrvUtf8ToWide(req->name, &WideLength);
    Pattern.Buffer = Wide;
    Pattern.Length = WideLength;
    Pattern.MaximumLength = WideLength;

    Iosb.Information = 0;
    if (!SrvImpersonate(Conn))
    {
        free(Wide);
        free(Buffer);
        return (int)STATUS_ACCESS_DENIED;
    }
    Status = NtQueryDirectoryFile(Open->Handle, NULL, NULL, NULL, &Iosb, Buffer, Length,
                                  (FILE_INFORMATION_CLASS)req->file_information_class,
                                  (req->flags & SMB2_RETURN_SINGLE_ENTRY) != 0,
                                  Wide != NULL ? &Pattern : NULL,
                                  (req->flags & (SMB2_RESTART_SCANS | SMB2_REOPEN)) != 0);
    SrvRevert(Conn);
    free(Wide);
    if (!NT_SUCCESS(Status) || Iosb.Information == 0)
    {
        free(Buffer);
        return (int)(NT_SUCCESS(Status) ? STATUS_NO_MORE_FILES : Status);
    }

    memset(rep, 0, sizeof(*rep));
    rep->output_buffer = Buffer;
    rep->output_buffer_length = (uint32_t)Iosb.Information;
    SrvQueue(smb2, smb2_cmd_query_directory_reply_async(smb2, req, rep, NULL, NULL),
             STATUS_SUCCESS);
    free(Buffer);
    return 1;
}

static int
SrvChangeNotify(struct smb2_server *srvr, struct smb2_context *smb2,
                struct smb2_change_notify_request *req,
                struct smb2_change_notify_reply *rep)
{
    /* No asynchronous completions yet */
    return (int)STATUS_NOT_SUPPORTED;
}

/* QUERY / SET INFO *********************************************************/

static int
SrvQueryInfo(struct smb2_server *srvr, struct smb2_context *smb2,
             struct smb2_query_info_request *req, struct smb2_query_info_reply *rep)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    uint8_t *Buffer;
    uint32_t Length;
    ULONG Needed = 0;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;

    Length = req->output_buffer_length;
    if (Length > SMBSRV_MAX_IO)
        Length = SMBSRV_MAX_IO;
    Buffer = calloc(1, Length ? Length : 1);
    if (Buffer == NULL)
        return (int)STATUS_INSUFFICIENT_RESOURCES;

    Iosb.Information = 0;
    if (!SrvImpersonate(Conn))
    {
        free(Buffer);
        return (int)STATUS_ACCESS_DENIED;
    }
    switch (req->info_type)
    {
        case SMB2_0_INFO_FILE:
            Status = NtQueryInformationFile(Open->Handle, &Iosb, Buffer, Length,
                                            (FILE_INFORMATION_CLASS)req->file_info_class);
            break;

        case SMB2_0_INFO_FILESYSTEM:
            Status = NtQueryVolumeInformationFile(Open->Handle, &Iosb, Buffer, Length,
                                                  (FS_INFORMATION_CLASS)req->file_info_class);
            break;

        case SMB2_0_INFO_SECURITY:
            Status = NtQuerySecurityObject(Open->Handle, req->additional_information,
                                           (PSECURITY_DESCRIPTOR)Buffer, Length, &Needed);
            if (NT_SUCCESS(Status))
                Iosb.Information = Needed;
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    SrvRevert(Conn);

    if (Status == STATUS_BUFFER_TOO_SMALL && req->info_type == SMB2_0_INFO_SECURITY)
    {
        /* MS-SMB2 3.3.5.20.3: tell the client how much it needs */
        free(Buffer);
        SrvQueueError(smb2, SMB2_QUERY_INFO, Status, &Needed, sizeof(Needed));
        return 1;
    }
    if (!NT_SUCCESS(Status))
    {
        free(Buffer);
        return (int)Status;
    }

    memset(rep, 0, sizeof(*rep));
    rep->output_buffer = Buffer;
    rep->output_buffer_length = (uint32_t)Iosb.Information;
    SrvQueue(smb2, smb2_cmd_query_info_reply_async(smb2, req, rep, NULL, NULL), Status);
    free(Buffer);
    return 1;
}

static NTSTATUS
SrvSetRenameOrLink(PSMBSRV_CONN Conn, PSMBSRV_OPEN Open, uint8_t InfoClass,
                   const uint8_t *Input, uint32_t InputLength)
{
    PSMBSRV_TREE Tree;
    FILE_RENAME_INFORMATION *Info;
    IO_STATUS_BLOCK Iosb;
    uint32_t NameLength;
    ULONG Size;
    PCWSTR Name;
    NTSTATUS Status;

    /* SMB2 FILE_RENAME_INFORMATION_TYPE_2: the 64-bit NT layout */
    if (InputLength < 20)
        return STATUS_INFO_LENGTH_MISMATCH;
    memcpy(&NameLength, Input + 16, 4);
    if (NameLength > InputLength - 20 || NameLength % sizeof(WCHAR) != 0 || NameLength == 0)
        return STATUS_INVALID_PARAMETER;

    Tree = SrvFindTree(Conn, Open->TreeId);
    if (Tree == NULL || Tree->IsPipe)
        return STATUS_INVALID_PARAMETER;

    Name = (PCWSTR)(Input + 20);
    if (Name[0] == L'\\')
    {
        Name++;
        NameLength -= sizeof(WCHAR);
    }
    if (!SrvIsSafePath(Name, NameLength / sizeof(WCHAR)))
        return STATUS_OBJECT_NAME_INVALID;

    Size = FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + NameLength;
    Info = calloc(1, Size);
    if (Info == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    Info->ReplaceIfExists = Input[0] != 0;
    Info->RootDirectory = Tree->Root;   /* the target is share-relative */
    Info->FileNameLength = NameLength;
    memcpy(Info->FileName, Name, NameLength);

    Status = NtSetInformationFile(Open->Handle, &Iosb, Info, Size,
                                  InfoClass == SMB2_FILE_RENAME_INFORMATION
                                      ? FileRenameInformation : FileLinkInformation);
    free(Info);
    return Status;
}

static int
SrvSetInfo(struct smb2_server *srvr, struct smb2_context *smb2, struct smb2_set_info_request *req)
{
    PSMBSRV_CONN Conn = SrvConn(smb2);
    PSMBSRV_OPEN Open;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    if (Conn == NULL)
        return (int)STATUS_INVALID_PARAMETER;
    Open = SrvFindOpen(smb2, Conn, req->file_id);
    if (Open == NULL)
        return (int)STATUS_FILE_CLOSED;
    if (req->input_data == NULL && req->buffer_length != 0)
        return (int)STATUS_INVALID_PARAMETER;

    if (!SrvImpersonate(Conn))
        return (int)STATUS_ACCESS_DENIED;
    switch (req->info_type)
    {
        case SMB2_0_INFO_FILE:
            if (req->file_info_class == SMB2_FILE_RENAME_INFORMATION ||
                req->file_info_class == SMB2_FILE_LINK_INFORMATION)
            {
                Status = SrvSetRenameOrLink(Conn, Open, req->file_info_class,
                                            req->input_data, req->buffer_length);
            }
            else if (req->file_info_class == SMB2_FILE_FULL_EA_INFORMATION)
            {
                Status = NtSetEaFile(Open->Handle, &Iosb, req->input_data, req->buffer_length);
            }
            else
            {
                Status = NtSetInformationFile(Open->Handle, &Iosb, req->input_data,
                                              req->buffer_length,
                                              (FILE_INFORMATION_CLASS)req->file_info_class);
            }
            break;

        case SMB2_0_INFO_FILESYSTEM:
            Status = NtSetVolumeInformationFile(Open->Handle, &Iosb, req->input_data,
                                                req->buffer_length,
                                                (FILE_INFORMATION_CLASS)req->file_info_class);
            break;

        case SMB2_0_INFO_SECURITY:
            Status = NtSetSecurityObject(Open->Handle, req->additional_information,
                                         (PSECURITY_DESCRIPTOR)req->input_data);
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    SrvRevert(Conn);
    SMBSRV_TRACE("smbsrv: set info %u/%u: 0x%08lx\n", req->info_type, req->file_info_class,
                 (unsigned long)Status);
    return NT_SUCCESS(Status) ? 0 : (int)Status;
}

/* MISC *********************************************************************/

static int
SrvEcho(struct smb2_server *srvr, struct smb2_context *smb2)
{
    return 0;
}

static int
SrvCancel(struct smb2_server *srvr, struct smb2_context *smb2)
{
    /* Nothing is ever pending, and CANCEL has no response */
    return 1;
}

static struct smb2_server_request_handlers SmbHandlers =
{
    .destruction_event = SrvDestruction,
#ifdef SMBSRV_HOST_TEST
    .authorize_user = SrvAuthorizeUser,
#endif
    .session_established = SrvSessionEstablished,
    .logoff_cmd = SrvLogoff,
    .tree_connect_cmd = SrvTreeConnect,
    .tree_disconnect_cmd = SrvTreeDisconnect,
    .create_cmd = SrvCreate,
    .close_cmd = SrvClose,
    .flush_cmd = SrvFlush,
    .read_cmd = SrvRead,
    .write_cmd = SrvWrite,
    .lock_cmd = SrvLock,
    .ioctl_cmd = SrvIoctl,
    .cancel_cmd = SrvCancel,
    .echo_cmd = SrvEcho,
    .query_directory_cmd = SrvQueryDirectory,
    .change_notify_cmd = SrvChangeNotify,
    .query_info_cmd = SrvQueryInfo,
    .set_info_cmd = SrvSetInfo,
    .ntlm_challenge = SrvChallenge,
#ifndef SMBSRV_HOST_TEST
    .ntlm_authenticate = SrvAuthenticate,
#endif
};

/* SERVICE INTERFACE ********************************************************/

static DWORD WINAPI
SmbSrvThread(LPVOID Parameter)
{
    int Error;

    Error = smb2_serve_port(&SmbServer, 64, SrvOnConnection, NULL);
    SMBSRV_TRACE("smbsrv: server loop ended (%d)\n", Error);
    return (DWORD)Error;
}

DWORD
SmbSrvStart(USHORT Port)
{
    WSADATA WsaData;
    DWORD Size;
    char Name[MAX_COMPUTERNAME_LENGTH + 1];

    if (SmbServerThread != NULL)
        return ERROR_SERVICE_ALREADY_RUNNING;

    if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0)
        return ERROR_NETWORK_UNREACHABLE;

    memset(&SmbServer, 0, sizeof(SmbServer));
    SmbServer.port = Port;
    SmbServer.handlers = &SmbHandlers;
    SmbServer.signing_enabled = 1;
    SmbServer.signing_required = 1;
    SmbServer.allow_anonymous = 0;
    SmbAuthChallenge(SmbServer.guid);
    SmbAuthChallenge(SmbServer.guid + 8);

    Size = sizeof(Name);
    if (GetComputerNameA(Name, &Size))
    {
        strncpy(SmbServer.hostname, Name, sizeof(SmbServer.hostname) - 1);
    }
    strncpy(SmbServer.domain, "WORKGROUP", sizeof(SmbServer.domain) - 1);

    SmbServerThread = CreateThread(NULL, 0, SmbSrvThread, NULL, 0, NULL);
    if (SmbServerThread == NULL)
        return GetLastError();
    return ERROR_SUCCESS;
}

VOID
SmbSrvStop(VOID)
{
    if (SmbServerThread == NULL)
        return;
    SmbServer.stop = 1;
    WaitForSingleObject(SmbServerThread, 5000);
    CloseHandle(SmbServerThread);
    SmbServerThread = NULL;
}
