#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    rtsp.c mdns.c test_rtsp.c -o "$work/test_rtsp"
"$work/test_rtsp"
dec=../../../../sdk/lib/3rdparty/h264bsd
cc -std=c11 -O1 -fsanitize=address -r "$dec"/*.c -o "$work/decoder.o"
cc -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address \
    -isystem ../../../../sdk/lib/3rdparty/minih264 \
    -isystem "$dec" h263.c h264.c mux.c demux.c picture.c test_video.c "$work/decoder.o" -o "$work/test_video"
"$work/test_video" "$work/video.h263" "$work/video.ts"

check_video()
{
    ffmpeg -v error -xerror -i "$1" -f null -
    ffprobe -v error -count_frames -select_streams v \
        -show_entries stream=codec_name,width,height,nb_read_frames -of csv=p=0 \
        "$1" > "$work/decoded"
    grep -Fx "$2" "$work/decoded"
}
check_video "$work/video.h263" h263,176,144,60
check_video "$work/video.ts" h264,640,480,60
