# DISM imaging commands

Install GNU patch and configure ReactOS with GCC or Clang and
`-DENABLE_DISM=ON`. CMake looks for a compatible target wimlib and falls
back to patched sources. Set `WIMLIB_SOURCE_DIR` for a pristine upstream tree. Build
`ninja dism`. The option adds dism.exe to System32. The imaging commands
support WIM information, listing, capture, append, export, delete, apply
and split. Run `dism /?` for syntax. Mounting, online servicing and FFU
operations are unsupported.

For a round-trip test on the target, run `smoke.cmd C:\ReactOS\system32\dism.exe`
with the actual path to the built executable. The test captures a directory,
compares the applied bytes, exercises multiple images, and checks that a
deleted image index fails. It leaves the scratch directory and log in TEMP
for inspection. An error for index 2 after deletion is expected.

## Source and compatibility

The command is adapted from
[LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc).
The source fallback uses the [upstream wimlib 1.14.5 release](https://wimlib.net/downloads/wimlib-1.14.5.tar.gz)
with [local SDK adaptations](../../../../sdk/lib/3rdparty/wimlib/reactos.patch).
The DISM source is GPL-2.0-or-later. This build uses libwim under its
LGPL-2.1-or-later option without libntfs-3g. See
`sdk/lib/3rdparty/wimlib/COPYING` and the accompanying license texts. Use LF line endings in the external checkout.

NT 5.2 builds select the serial compressor because kernel32 lacks native
condition variables. Later targets keep the parallel compressor. The library
uses 64-bit file positioning for truncation and the thread-local CRT time
conversion available on NT 5.2. The ReactOS x86 SDK lacks several SHA-1
intrinsics, so these builds use wimlib's portable SHA-1 implementation.
