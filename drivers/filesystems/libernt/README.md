# Optional LiberNT filesystem drivers

These experimental drivers use a separate, trusted LiberNT checkout. The default
build keeps Ext2Fsd and does not require LiberNT. The drivers are licensed under
GPL-3.0-or-later. Review the licenses of the drivers, their linked libraries
and your image before distributing a combined build. In particular, check the
i386 GCC PSEH3 objects, whose headers refer to the top-level GPLv2 COPYING
file. The two GPL files in this revision of lwext4, `ext4_extent.c` and
`ext4_xattr.c`, permit later GPL versions. The exFAT recognizer in
`../fs_rec/exfat.c` is MIT licensed.

CMake locates or fetches pinned sources automatically. For a local override,
set `LIBERNT_FS_SOURCE_DIR` to the checkout below. The ext4 build runs
the lwext4 CMake project from the supplied directory.

```sh
git clone https://github.com/LiberNT/LiberNT.git
git -C LiberNT checkout --detach 8f778c83a9ff253ac52645663a17a32b2dfe91cc
```

Append these options to the fork's normal cross-build configuration. You may
enable either driver independently.

```sh
-DLIBERNT_EXFAT=ON -DLIBERNT_EXT4=ON
```

Build the enabled targets (`exfat`, `ext4`) and `fs_rec`, then build a fresh
image to include the services and the matching recognizer. Enabling ext4
replaces Ext2Fsd in that image for **all** ext-family volumes. The drivers use
newer header declarations locally. The kernel target stays unchanged.

Both drivers can write to disk. Use disposable VM disk images until mount,
read, write, flush, remount, and offline filesystem checks pass. Include 512-byte
and 4096-byte logical sectors, UTF-8 filenames for ext4 and long names for
exFAT. Check that the default build still mounts the ext-family test image
with Ext2Fsd. Driver compilation alone does not establish runtime compatibility.
