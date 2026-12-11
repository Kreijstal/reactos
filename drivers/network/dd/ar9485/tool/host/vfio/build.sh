#!/bin/bash
# Build the ar9287emu device model (host) and its guest tool wlango.exe.
#   LIBVFIO_USER=<libvfio-user source tree, built with meson/ninja into build/>
#   build.sh [outdir]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE}
L=${LIBVFIO_USER:?set LIBVFIO_USER to a built libvfio-user tree}
gcc -O2 -g -Wall -Wextra -I"$L/include" -o "$OUT/ar9287emu" "$HERE/ar9287emu.c" \
    -L"$L/build/lib" -Wl,-rpath,"$L/build/lib" -lvfio-user -pthread
x86_64-w64-mingw32-gcc -O2 -Wall -nostdlib -nostartfiles -e mainCRTStartup \
    -o "$OUT/wlango.exe" "$HERE/wlango.c" -lwlanapi -liphlpapi -luser32 -lkernel32 -lgcc
"$HERE/../ath9k/build-and-run.sh" "$OUT/ar9287test" -eeprom "$OUT/eeprom.bin"
