#!/bin/sh
# Builds the device models and the probe on the host (needs libusbredirparser).
set -e
cd "$(dirname "$0")"
OUT=${1:-.}
CFLAGS="-O2 -g -Wall -Wextra -Wno-unused-parameter"
cc $CFLAGS -o "$OUT/ax88179_model" usbdev.c ax88179_model.c -lusbredirparser
cc $CFLAGS -o "$OUT/rtl8153_model" usbdev.c rtl8153_model.c -lusbredirparser
cc $CFLAGS -o "$OUT/ncm_model" usbdev.c ncm_model.c -lusbredirparser
cc $CFLAGS -o "$OUT/netprobe" netprobe.c
