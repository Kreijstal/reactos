#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The two Windows processes talk over local mailslots. No RF or host IP changes.
set -eu
[ "$#" -eq 2 ] || { echo "usage: $0 test-output-directory path/to/roscast.exe" >&2; exit 2; }
src=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
cast="$src/../../../../../base/applications/network/roscast"
umask 077
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp "$1/test-radio.exe" "$1/ar9485.conf" "$work/"
cp "$2" "$work/roscast.exe"
cd "$work"
unset DISPLAY
export WINEDEBUG=-all WINEPREFIX="$work/prefix"
cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    "$src/test_frames.c" -o test_frames
./test_frames
"${CROSS_COMPILE:-x86_64-w64-mingw32-}gcc" -O2 -Wall -Wextra -Werror \
    "$cast/direct.c" "$cast/test_direct.c" -o test_direct.exe
timeout 60s wine test_direct.exe >pipe.log
grep 'PASS Wi-Fi Direct' pipe.log
if grep -q 'must-never-be-printed' pipe.log; then exit 1; fi
"${CROSS_COMPILE:-x86_64-w64-mingw32-}gcc" -O2 -Wall -Wextra -Werror \
    "$src/test_pair.c" -o test_pair.exe
timeout 200s wine test_pair.exe
timeout 20s wineserver -w
