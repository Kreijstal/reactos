#!/usr/bin/env bash
# Build the vfio-user server for the RTL8723BE model (rtl8723be_vfu.c).
# Usage: LIBVFIO_USER=/path/to/libvfio-user build.sh [output]
# (libvfio-user built with: meson setup build && ninja -C build)
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
L=${LIBVFIO_USER:?set LIBVFIO_USER to a built libvfio-user tree}
OUT=${1:-$HERE/rtl8723be_vfu}

cc -O2 -g -Wall -I"$L/include" -I"$HERE/../host" -o "$OUT" \
    "$HERE/rtl8723be_vfu.c" "$HERE/../host/rtl8723be_sim.c" \
    -L"$L/build/lib" -Wl,-rpath,"$L/build/lib" -lvfio-user -pthread
echo "$OUT"
