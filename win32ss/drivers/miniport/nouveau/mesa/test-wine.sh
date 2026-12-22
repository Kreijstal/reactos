#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Use a private prefix so this never changes the user's ICD preference.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
build=$(realpath "${1:?pass the ReactOS amd64 build directory}")
work=$(mktemp -d)
export WINEPREFIX="$work/prefix" WINEDEBUG=-all
trap 'rm -rf "$work"' EXIT
cp "$build/dll/opengl/opengl32/opengl32.dll" "$work/"
cp "$build/win32ss/drivers/rosmesa-work/rosmesa.dll" "$work/"
x86_64-w64-mingw32-gcc -Wall -Wextra -Werror -DNV_MESA_TEST "$here/mesa-test.c" "$here/../test_submit.c" "$here/../../radeon/test_dma.c" \
    -o "$work/mesa-test.exe" -lopengl32 -lgdi32 -luser32
cd "$work"
wineboot -u
key='HKLM\Software\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa'
wine reg add "$key" /v Dll /d rosmesa.dll /f
for v in Version DriverVersion; do
    wine reg add "$key" /v "$v" /t REG_DWORD /d 1 /f
done
# Wine has no ReactOS display miniport. Select the same ICD by name.
wine reg add 'HKCU\Software\ReactOS\OpenGL' /ve /d RosMesa /f
WINEDLLOVERRIDES=opengl32=n wine mesa-test.exe
wineserver -w
