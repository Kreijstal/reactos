/*
 * PROJECT:     ReactOS Server Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Share database - interface
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#ifndef _SRVSVC_SHARE_H_
#define _SRVSVC_SHARE_H_

#define SMBSRV_MAX_SHARE_NAME 80

typedef struct _SMBSRV_SHARE
{
    WCHAR Name[SMBSRV_MAX_SHARE_NAME + 1];
    WCHAR Path[MAX_PATH];
    WCHAR Remark[256];
    DWORD Type;             /* STYPE_* */
    DWORD MaxUses;
    BOOL Special;           /* administrative share: X$, ADMIN$, IPC$ */
} SMBSRV_SHARE, *PSMBSRV_SHARE;

DWORD ShareDbEnum(PSMBSRV_SHARE *Shares, PDWORD Count);
BOOL ShareDbLookup(PCWSTR Name, PSMBSRV_SHARE Share);
DWORD ShareDbAdd(const SMBSRV_SHARE *Share);
DWORD ShareDbDel(PCWSTR Name);
BOOL ShareDbIsNullSessionShare(PCWSTR Name);

/* SMB server engine (smbsrv.c) */
DWORD SmbSrvStart(USHORT Port);
VOID SmbSrvStop(VOID);

#endif /* _SRVSVC_SHARE_H_ */
