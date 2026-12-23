#!/usr/bin/env bash
# Build the usbredir device (rtw88_redir.c + the chip model).  Needs
# libusbredirparser (usbredir >= 0.8).
#   build.sh [OUT]   then: OUT PORT FIRMWARE [-chip 8821c|8814a] [-v]
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
RTW88=$(cd "$HERE/../.." && pwd)

gcc -std=gnu11 -funsigned-char -O2 -g -Wall -Wno-unused-function \
    -Wno-address-of-packed-member -Wno-pointer-sign \
    -DRTW88_HOST_TEST -I"$RTW88/rtw88" -I"$RTW88/tool/host" \
    $(pkg-config --cflags libusbredirparser-0.5) \
    -o "${1:-$HERE/rtw88_redir}" \
    "$HERE/rtw88_redir.c" "$RTW88/tool/host/rtw88_sim.c" \
    $(pkg-config --libs libusbredirparser-0.5)
