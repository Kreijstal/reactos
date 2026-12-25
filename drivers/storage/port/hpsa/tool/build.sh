#!/bin/bash
# Build the cissemu controller model (host side).
#   LIBVFIO_USER=<libvfio-user source tree, built with meson/ninja into build/>
#   build.sh [outdir]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:-$HERE}
L=${LIBVFIO_USER:?set LIBVFIO_USER to a built libvfio-user tree}
gcc -O2 -g -Wall -Wextra -I"$L/include" -o "$OUT/cissemu" "$HERE/cissemu.c" \
    -L"$L/build/lib" -Wl,-rpath,"$L/build/lib" -lvfio-user -pthread
