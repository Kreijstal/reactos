#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?pass a work directory outside the source tree}"
cd "$1"
version=25.0.7
archive=mesa-$version.tar.xz
if [[ ! -f $archive ]]; then
    curl -fLSs --retry 3 "https://archive.mesa3d.org/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6  $archive" | sha256sum -c -
if [[ ! -d mesa-$version ]]; then
    tar -xf "$archive"
fi
meson setup --reconfigure build "mesa-$version" --cross-file "$here/mingw.ini" \
    --wrap-mode=nofallback --buildtype=release -Doptimization=1 \
    -Dplatforms=windows -Dgallium-drivers=softpipe -Dgallium-wgl-dll-name=rosmesa \
    -Dvulkan-drivers= -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled \
    -Dexpat=disabled -Degl=disabled -Dglx=disabled -Dgles1=disabled \
    -Dgles2=disabled -Dgbm=disabled -Dbuild-tests=false
ninja -C build -j "${JOBS:-8}" src/gallium/targets/wgl/rosmesa.dll
x86_64-w64-mingw32-strip --strip-unneeded -o rosmesa.dll build/src/gallium/targets/wgl/rosmesa.dll
