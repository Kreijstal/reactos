#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the Windows control plane from the unmodified upstream tarball.
set -eu
[ "$#" -eq 2 ] || { echo "usage: $0 wpa_supplicant-2.12.2.tar.gz output-directory" >&2; exit 2; }
src=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
mkdir -p "$2"
out=$(CDPATH= cd -- "$2" && pwd)
work=$(mktemp -d "$out/build.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$1" "$work/upstream.tar.gz"
cd "$work"
echo '69355cba5418b1beefbb0ab1dee8516ad863b19abab942b22535b6cd113012c5  upstream.tar.gz' | sha256sum -c -
tar xzf upstream.tar.gz
cd wpa_supplicant-2.12.2
patch -s -p1 < "$src/windows.patch"
cp "$src/driver_ar9485.c" "$src/transport.h" "$src/frames.h" "$src/address.h" "$src/lease.h" src/drivers/
cp "$src/supplicant.config" wpa_supplicant/.config
prefix=${CROSS_COMPILE:-x86_64-w64-mingw32-}
build()
{
    make -C wpa_supplicant -j"${JOBS:-5}" CC="${prefix}gcc" wpa_supplicant > "$out/$1.log" 2>&1 ||
        { tail -60 "$out/$1.log" >&2; exit 1; }
    "${prefix}strip" -o "$work/$1.exe" wpa_supplicant/wpa_supplicant.exe
    mv "$work/$1.exe" "$out/"
}
build ar9485wpa
cp README "$out/ar9485wpa.txt"
cp "$src/ar9485.conf" "$out/"
# The test transport is compiled only into a separate test executable.
if [ "${BUILD_RADIO_TEST:-0}" = 1 ]; then
    cp "$src/test_radio.h" "$src/test_lease.h" src/drivers/
    { echo '#define AR9485_TEST_RADIO 1'; cat "$src/driver_ar9485.c"; } > src/drivers/driver_ar9485.c
    build test-radio
fi
