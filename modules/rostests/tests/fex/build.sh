#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
source_dir=$(dirname "$0")
out=${1:-.}
mkdir -p "$out"
for cpu in i686 x86_64 aarch64; do
    entry=GuestEntry
    if [ "$cpu" = i686 ]; then entry=_GuestEntry; fi
    "$cpu-w64-mingw32-gcc" -Wall -Wextra -Werror -O2 -ffreestanding -nostdlib \
        -Wl,--entry,"$entry" -Wl,--subsystem,console "$source_dir/guest.c" \
        -lkernel32 -o "$out/fex-$cpu.exe"
done
for cpu in i686 x86_64 aarch64; do
    entry=NativeEntry
    if [ "$cpu" = i686 ]; then entry='_NativeEntry@4'; fi
    "$cpu-w64-mingw32-gcc" -Wall -Wextra -Werror -O2 -ffreestanding -nostdlib \
        -Wl,--entry,"$entry" -Wl,--subsystem,native "$source_dir/native.c" \
        -lntdll -o "$out/native-$cpu.exe"
done
