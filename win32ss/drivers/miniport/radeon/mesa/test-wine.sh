#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run rosmesa.dll's r600 path under Wine against the host model of
# radeonfb (rosdrm/model.c), through the ReactOS opengl32.dll.
# Usage: test-wine.sh REACTOS_BUILD_DIR ROSMESA_DLL [FRAMES]
# MESA_SRC defaults to the patched tree build.sh left beside rosmesa.dll.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
radeon=$here/..
build=$(realpath "${1:?pass the ReactOS amd64 build directory}")
dll=$(realpath "${2:?pass rosmesa.dll from build.sh}")
frames=${3:-60}
mesa=$(realpath "${MESA_SRC:-$(dirname "$dll")/radeon-mesa-25.0.7}")
work=$(mktemp -d "${TMPDIR:-/tmp}/aruba-wine.XXXXXX")
export WINEPREFIX="$work/prefix" WINEDEBUG=-all
[[ -n ${KEEP:-} ]] || trap 'rm -rf "$work"' EXIT
cc="x86_64-w64-mingw32-gcc -O1 -Wall -Wextra -Werror"
cp "$build/dll/opengl/opengl32/opengl32.dll" "$dll" "$work/"
$cc -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -shared -I"$radeon" -o "$work/rdrmmodel.dll" \
    "$here/rosdrm/model.c" "$radeon/drm/rdrm.c" "$radeon/drm/rdrm_info.c" \
    "$radeon/drm/evergreen_cs.c" "$radeon/drm/radeon_cs_util.c"
$cc -I"$here/rosdrm/include" -I"$radeon/drm" -I"$mesa/include" -o "$work/test_rosdrm.exe" \
    "$here/rosdrm/test_rosdrm.c" "$here/rosdrm/rosdrm.c" -lgdi32
$cc -I"$here/rosdrm/include" -I"$radeon/drm" -I"$mesa/include" -o "$work/test_display.exe" \
    "$here/rosdrm/test_display.c" "$here/rosdrm/rosdrm.c"
$cc "$here/aruba-gl.c" -o "$work/aruba-gl.exe" -lopengl32 -lgdi32 -luser32
cd "$work"
wineboot -u
# /reg:64: wine reg is the 32-bit one and would write WOW6432Node.
key='HKLM\Software\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa'
wine reg add "$key" /v Dll /d rosmesa.dll /reg:64 /f
for v in Version DriverVersion; do
    wine reg add "$key" /v "$v" /t REG_DWORD /d 1 /reg:64 /f
done
wine reg add 'HKCU\Software\ReactOS\OpenGL' /ve /d RosMesa /f
echo "work $work"
status=0
ROSDRM_MODEL=rdrmmodel.dll wine test_rosdrm.exe || status=$?
[[ $status = 0 ]] && { wine test_display.exe || status=$?; }
[[ $status = 0 ]] && { WINEDLLOVERRIDES=opengl32=n ROSDRM_MODEL=rdrmmodel.dll wine aruba-gl.exe "$frames" || status=$?; }
wineserver -w
exit $status
