#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run rosmesa.dll's nvc0 path under Wine against the host model of
# nouveau.sys (nvdrm/model.c: drm/ndrm.c on the GF114 model), through the
# ReactOS opengl32.dll.
# Usage: test-nvc0-wine.sh REACTOS_BUILD_DIR ROSMESA_DLL [FRAMES]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nv=$here/..
build=$(realpath "${1:?pass the ReactOS amd64 build directory}")
dll=$(realpath "${2:?pass rosmesa.dll from build.sh}")
frames=${3:-10}
work=$(mktemp -d "${TMPDIR:-/tmp}/nvc0-wine.XXXXXX")
export WINEPREFIX="$work/prefix" WINEDEBUG=-all
[[ -n ${KEEP:-} ]] || trap 'rm -rf "$work"' EXIT
cc="x86_64-w64-mingw32-gcc -O1 -Wall -Wextra -Werror"
cp "$build/dll/opengl/opengl32/opengl32.dll" "$dll" "$work/"
$cc -std=gnu11 -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
    -shared -I"$nv" -o "$work/nvdrmmodel.dll" "$here/nvdrm/model.c"
$cc "$here/nvc0-gl.c" -o "$work/nvc0-gl.exe" -lopengl32 -lgdi32 -luser32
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
# winedbg=d: a crash ends the run instead of waiting on the debugger.
WINEDLLOVERRIDES='opengl32=n;winedbg.exe=d' NVDRM_MODEL=nvdrmmodel.dll wine nvc0-gl.exe "$frames" 2>&1 |
    tee "$work/run.log" || status=$?
wineserver -k
# The model's own verdict: every push flushed, nothing lost.
tr -d '\r' < "$work/run.log" | grep -q '^nvdrm model: .* lost 0 .*violations 0$' ||
    status=${status/#0/1}
echo "test-nvc0-wine: $([[ $status == 0 ]] && echo PASS || echo "FAIL ($status)")"
exit $status
