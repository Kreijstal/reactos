#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Cross-build rosmesa.dll, the Mesa WGL ICD with r600 for radeonfb's KMS
# subset (through rosdrm), nvc0 for nouveau.sys's kernel ABI subset (through
# nvdrm, nouveau/mesa), iris for intelfb.sys's (through idrm, intel/mesa) and
# softpipe. Usage: build.sh WORKDIR [TRIPLET]
# TRIPLET is the mingw-w64 target, x86_64-w64-mingw32 (the default) or
# i686-w64-mingw32 for the 32-bit ICD of WoW64 processes.
# The result is WORKDIR/rosmesa.dll; ../../../rosmesa.cmake runs this for every
# amd64 build and for its WoW64 guest.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nv=$(cd "$here/../../nouveau" && pwd)
intel=$(cd "$here/../../intel" && pwd)
mkdir -p "${1:?pass a work directory outside the source tree}"
triplet=${2:-x86_64-w64-mingw32}
case $triplet in
x86_64-w64-mingw32) cpu=x86_64 ;;
i686-w64-mingw32) cpu=x86 ;;
*) echo "build.sh: unknown target $triplet" >&2; exit 1 ;;
esac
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
stamp=$(cat "$here"/patches/*.patch "$nv"/mesa/patches/*.patch "$intel"/mesa/patches/*.patch | sha256sum | cut -c1-16)
if [[ ! -f $src/.patches-$stamp ]]; then
    rm -rf "$src"
    tmp=$(mktemp -d ./mesa.XXXXXXXX)
    tar -xf "$archive" --strip-components=1 -C "$tmp"
    # radeon's first: nouveau's apply on top of them, and intel's on top of those.
    for p in "$here"/patches/*.patch "$nv"/mesa/patches/*.patch "$intel"/mesa/patches/*.patch; do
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
idrm=$src/src/gallium/winsys/iris/idrm
mkdir -p "$idrm"
cp -r "$intel/mesa/idrm/include" "$intel/mesa/idrm/idrm.c" "$intel/drm/idrm_proto.h" "$idrm/"

# nouveau/mesa/mingw.ini, retargeted for i686.
cross=$nv/mesa/mingw.ini
if [[ $cpu != x86_64 ]]; then
    sed -e "s/x86_64-w64-mingw32-/$triplet-/" \
        -e "s/^cpu_family = .*/cpu_family = '$cpu'/" -e "s/^cpu = .*/cpu = '${triplet%%-*}'/" \
        "$cross" > cross.ini
    cross=$PWD/cross.ini
fi
meson setup --reconfigure build "$src" --cross-file "$cross" \
    --wrap-mode=nofallback --buildtype=release -Doptimization=1 \
    -Dplatforms=windows -Dgallium-drivers=softpipe,r600,nouveau,iris -Dgallium-wgl-dll-name=rosmesa \
    -Dvulkan-drivers= -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled \
    -Dexpat=disabled -Degl=disabled -Dglx=disabled -Dgles1=disabled \
    -Dgles2=disabled -Dgbm=disabled -Dbuild-tests=false
ninja -C build -j "${JOBS:-8}" src/gallium/targets/wgl/rosmesa.dll
"$triplet-strip" --strip-unneeded -o rosmesa.dll build/src/gallium/targets/wgl/rosmesa.dll
