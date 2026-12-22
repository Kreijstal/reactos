#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Run native tests independently of the ReactOS cross-build and the radio.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT

run_test()
{
    name=$1
    shift
    "${HOST_CC:-cc}" -std=c11 -O1 -g -Wall -Wextra -Werror \
        -fsanitize=address,undefined "$@" -o "$work/$name"
    "$work/$name"
}

app=../../base/applications/network/btprofile
run_test client "$app/test_profiles.c" "$app/obex.c" "$app/control.c"
run_test drivers -Itests/host tests/test_profiles.c btha2dp/sbc.c
run_test ar3012 bthusb/test_ar3012.c
