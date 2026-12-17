#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-build rosmesa.dll, the Mesa WGL ICD with r600 for radeonfb's KMS
# subset (through rosdrm), nvc0 for nouveau.sys's kernel ABI subset (through
# nvdrm, nouveau/mesa) and softpipe. Usage: build.sh WORKDIR
# The result is WORKDIR/rosmesa.dll; ../../../rosmesa.cmake runs this for every amd64 build.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nv=$(cd "$here/../../nouveau" && pwd)
mkdir -p "${1:?pass a work directory outside the source tree}"
cd "$1"
version=25.0.7
archive=mesa-$version.tar.xz
if [[ ! -f $archive ]]; then
    curl -fLSs --retry 3 "https://archive.mesa3d.org/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6  $archive" | sha256sum -c -

# A tree patched by an older set of patches is rebuilt from the archive.
src=radeon-mesa-$version
stamp=$(cat "$here"/patches/*.patch "$nv"/mesa/patches/*.patch | sha256sum | cut -c1-16)
if [[ ! -f $src/.patches-$stamp ]]; then
    rm -rf "$src"
    tmp=$(mktemp -d ./mesa.XXXXXXXX)
    tar -xf "$archive" --strip-components=1 -C "$tmp"
    # radeon's first: nouveau's apply on top of them.
    for p in "$here"/patches/*.patch "$nv"/mesa/patches/*.patch; do
        patch -d "$tmp" -p1 -s < "$p"
    done
    touch "$tmp/.patches-$stamp"
    mv "$tmp" "$src"
fi
rosdrm=$src/src/gallium/winsys/radeon/rosdrm
mkdir -p "$rosdrm"
cp -r "$here/rosdrm/include" "$here/rosdrm/rosdrm.c" "$here/../drm/rdrm_proto.h" "$rosdrm/"
nvdrm=$src/src/gallium/winsys/nouveau/nvdrm
mkdir -p "$nvdrm"
cp -r "$nv/mesa/nvdrm/include" "$nv/mesa/nvdrm/nvdrm.c" "$nv/drm/ndrm_proto.h" "$nvdrm/"

meson setup --reconfigure build "$src" --cross-file "$here/../../nouveau/mesa/mingw.ini" \
    --wrap-mode=nofallback --buildtype=release -Doptimization=1 \
    -Dplatforms=windows -Dgallium-drivers=softpipe,r600,nouveau -Dgallium-wgl-dll-name=rosmesa \
    -Dvulkan-drivers= -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled \
    -Dexpat=disabled -Degl=disabled -Dglx=disabled -Dgles1=disabled \
    -Dgles2=disabled -Dgbm=disabled -Dbuild-tests=false
ninja -C build -j "${JOBS:-8}" src/gallium/targets/wgl/rosmesa.dll
x86_64-w64-mingw32-strip --strip-unneeded -o rosmesa.dll build/src/gallium/targets/wgl/rosmesa.dll
