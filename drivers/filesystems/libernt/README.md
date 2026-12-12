# Optional LiberNT filesystem drivers

The driver sources live in `drivers/filesystems/exfat` and
`drivers/filesystems/ext4`. They come from [LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc).
The default build keeps Ext2Fsd. The drivers are licensed under
GPL-3.0-or-later. Review the licenses of the drivers, their linked libraries
and your image before distributing a combined build. In particular, check the
i386 GCC PSEH3 objects, whose headers refer to the top-level GPLv2 COPYING
file. The two GPL files in this revision of lwext4, `ext4_extent.c` and
`ext4_xattr.c`, permit later GPL versions. The exFAT recognizer in
`../fs_rec/exfat.c` is MIT licensed.

## Independent libraries

CMake looks for compatible installed sources under `src/<name>` and
`share/<name>` in a search prefix. Otherwise it downloads only the enabled
library's upstream source archive and verifies its SHA-256. Install GNU
patch on the build host. The build applies the compatibility changes in a
private directory. The two hashes on each manifest line verify the
normalized input and patched output respectively.

* exFAT uses FatFs R0.16. Point `FATFS_SOURCE_DIR` at the unpacked release
  or its `source` directory. The patch incorporates upstream patches 1 and 2,
  Windows kernel types, exFAT settings and LiberNT's chain and bitmap changes.
  See [FatFs port notes](https://github.com/LiberNT/LiberNT/blob/8f778c83a9ff253ac52645663a17a32b2dfe91cc/sdk/lib/3rdparty/fatfs/README.reactos)
  for attribution, the upstream patch hashes and patent considerations.
* ext4 uses [lwext4 58bcf89a](https://github.com/gkostka/lwext4/tree/58bcf89a121b72d4fb66334f1693d3b30e4cb9c5).
  Point `LWEXT4_SOURCE_DIR` at that checkout. The patch includes
  [LiberNT's changes](https://github.com/LiberNT/LiberNT/blob/8f778c83a9ff253ac52645663a17a32b2dfe91cc/sdk/lib/3rdparty/lwext4/LIBERNT.md)
  to checksums, journal recovery, allocation and resize support. The local
  CMake file builds the low-level library directly.

For an offline build, supply local sources or reuse a populated cache with
`-DFETCHCONTENT_FULLY_DISCONNECTED=ON`. Neither driver requires a LiberNT
checkout.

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
