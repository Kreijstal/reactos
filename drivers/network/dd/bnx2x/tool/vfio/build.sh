#!/bin/bash
# Build the bnx2xemu device model.
#   LIBVFIO_USER=<libvfio-user source tree, built with meson/ninja into build/>
#   build.sh [outdir]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE}
L=${LIBVFIO_USER:?set LIBVFIO_USER to a built libvfio-user tree}
gcc -O2 -g -Wall -Wextra -Wno-address-of-packed-member -I"$L/include" -I"$HERE/../../linux" \
    -o "$OUT/bnx2xemu" "$HERE/bnx2xemu.c" \
    -L"$L/build/lib" -Wl,-rpath,"$L/build/lib" -lvfio-user -lz -pthread
