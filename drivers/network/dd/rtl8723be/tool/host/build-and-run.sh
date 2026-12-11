#!/usr/bin/env bash
# Build and run the rtlwifi hardware-layer host test (rtl8723betest.c):
# every source the driver links from rtlwifi/ against the RTL8723BE model.
# Usage: build-and-run.sh [rtl8723befw_36.bin [rtl8723befw.bin]] [-v]
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
DRV=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-$HERE/rtl8723betest}
FW=${1:-$DRV/firmware/rtl8723befw_36.bin}
ALT=${2:-$DRV/firmware/rtl8723befw.bin}
[ "$ALT" = "-v" ] && ALT=$DRV/firmware/rtl8723befw.bin

gcc -std=gnu11 -funsigned-char -O1 -g -Wall -Wno-unused-function \
    -Wno-address-of-packed-member -Wno-pointer-sign \
    -Wno-unused-but-set-variable -Wno-unused-variable \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=shift,alignment \
    -DRTW88_HOST_TEST -I"$DRV/rtlwifi" -I"$HERE" \
    -o "$OUT" \
    "$HERE/rtl8723betest.c" "$HERE/rtl8723be_sim.c" \
    $(find "$DRV/rtlwifi" -name '*.c' | sort)

"$OUT" "$FW" "$ALT" "${@:3}"
