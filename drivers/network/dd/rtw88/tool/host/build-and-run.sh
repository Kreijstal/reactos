#!/usr/bin/env bash
# Build and run the rtw88 hardware-layer host test (rtw88test.c): every
# source the driver links from rtw88/, against the model of each chip it
# drives (RTL8821CU, RTL8814AU), with that chip's firmware.
# Usage: build-and-run.sh [-v]
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
RTW88=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-$HERE/rtw88test}

gcc -std=gnu11 -funsigned-char -O1 -g -Wall -Wno-unused-function \
    -Wno-address-of-packed-member -Wno-pointer-sign \
    -Wno-unused-but-set-variable -Wno-unused-variable \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=shift \
    -DRTW88_HOST_TEST -I"$RTW88/rtw88" -I"$HERE" \
    -o "$OUT" \
    "$HERE/rtw88test.c" "$HERE/rtw88_sim.c" "$RTW88"/rtw88/*.c

"$OUT" -chip 8821c "$RTW88/firmware/rtw8821c_fw.bin" "$@"
"$OUT" -chip 8814a "$RTW88/firmware/rtw8814a_fw.bin" "$@"
