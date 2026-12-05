#!/usr/bin/env bash
# Build and run the ath9k hardware-layer host test (ar9287test.c): every
# source under ath9k/ linked against a simulated AR9287 register file.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
AR9485=$(cd "$HERE/../../.." && pwd)
OUT=${1:-$HERE/ar9287test}

gcc -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
    -Wno-missing-field-initializers -Wno-unused-but-set-variable -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined \
    -DAR9485_HOST_TEST -I"$HERE" -I"$AR9485/ath9k" \
    -o "$OUT" \
    "$HERE/ar9287test.c" "$AR9485"/ath9k/*.c

"$OUT" "${@:2}"
