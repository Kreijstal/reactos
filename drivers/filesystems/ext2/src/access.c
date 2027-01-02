/*
 * COPYRIGHT:        See COPYRIGHT.TXT
 * PROJECT:          Ext2 File System Driver for WinNT/2K/XP
 * FILE:             access.c
 * PROGRAMMER:       Matt Wu <mattwu@163.com>
 * HOMEPAGE:         http://www.ext2fsd.com
 * UPDATE HISTORY:
 */

/* INCLUDES *****************************************************************/

#include "ext2fs.h"

/* GLOBALS ***************************************************************/

extern PEXT2_GLOBAL Ext2Global;

/* DEFINITIONS *************************************************************/

int Ext2CheckInodeAccess(PEXT2_VCB Vcb, struct inode *in, int attempt)
{
    int granted = 0;

    uid_t uid = Vcb->uid;
    gid_t gid = Vcb->gid;

    if (IsFlagOn(Vcb->Flags, VCB_USER_EIDS)) {
        uid = Vcb->euid;
        gid = Vcb->egid;
    }

    if (!uid || uid == in->i_uid) {
        /* grant all access for inode owner or root */
        granted = Ext2FileCanRead | Ext2FileCanWrite | Ext2FileCanExecute;
    } else if (gid == in->i_gid) {
        if (Ext2IsGroupReadOnly(in->i_mode))
            granted = Ext2FileCanRead | Ext2FileCanExecute;
        else if (Ext2IsGroupWritable(in->i_mode))
            granted = Ext2FileCanRead | Ext2FileCanWrite | Ext2FileCanExecute;
    } else {
        if (Ext2IsOtherReadOnly(in->i_mode))
            granted = Ext2FileCanRead | Ext2FileCanExecute;
        else if (Ext2IsOtherWritable(in->i_mode))
            granted = Ext2FileCanRead | Ext2FileCanWrite | Ext2FileCanExecute;

    }

    return IsFlagOn(granted, attempt);
}

int Ext2CheckFileAccess(PEXT2_VCB Vcb, PEXT2_MCB Mcb, int attempt)
{
    return Ext2CheckInodeAccess(Vcb, &Mcb->Inode, attempt);
}

/* What the block of the extended attributes adds to i_blocks */
ULONG Ext2InodeEaBlocks(struct inode *in)
{
    return in->i_file_acl ? (ULONG)(in->i_sb->s_blocksize >> 9) : 0;
}

/* Is the path of this symbolic link in the inode, instead of in a block? */
BOOLEAN Ext2IsFastSymlink(struct inode *in)
{
    return S_ISLNK(in->i_mode) &&
           in->i_size < EXT2_LINKLEN_IN_INODE &&
           in->i_blocks <= Ext2InodeEaBlocks(in);
}

/* Attributes of a file as far as its inode tells them */
ULONG Ext2InodeAttributes(PEXT2_VCB Vcb, struct inode *in)
{
    ULONG Attributes = 0;

    if (S_ISLNK(in->i_mode)) {
        return FILE_ATTRIBUTE_REPARSE_POINT;
    }

    if (S_ISDIR(in->i_mode)) {
        Attributes = FILE_ATTRIBUTE_DIRECTORY;
    } else if (S_ISREG(in->i_mode)) {
        /* nobody has recorded a backup of it */
        Attributes = FILE_ATTRIBUTE_ARCHIVE;
    }

    if (!Ext2IsOwnerWritable(in->i_mode) ||
        !Ext2CheckInodeAccess(Vcb, in, Ext2FileCanWrite)) {
        Attributes |= FILE_ATTRIBUTE_READONLY;
    }

    return Attributes;
}
