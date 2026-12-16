#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Capture the command streams Mesa r600 sends radeonfb, on a Linux host
# without an AMD GPU: Mesa 25.0.7 with the radeonfb patches, built for
# Linux, runs each scene on the capture drm-shim, which answers like
# radeonfb on the ASUS X550DP and writes every CS out.
#   capture.sh WORKDIR [scene...]      (default scenes: tri gears tex)
# Output: WORKDIR/capture/<scene>/cs-NNN.txt
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
radeon=$(cd "$here/../.." && pwd)
work=${1:?pass a work directory outside the source tree}
shift
scenes=("$@")
[[ ${#scenes[@]} -gt 0 ]] || scenes=(tri gears tex)
mkdir -p "$work"
cd "$work"
version=25.0.7
archive=mesa-$version.tar.xz
if [[ ! -f $archive ]]; then
    curl -fLSs --retry 3 "https://archive.mesa3d.org/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6  $archive" | sha256sum -c -

src=linux-mesa-$version
if [[ ! -d $src ]]; then
    tmp=$(mktemp -d ./capture.XXXXXXXX)
    tar -xf "$archive" --strip-components=1 -C "$tmp"
    for p in "$radeon"/mesa/patches/*.patch; do
        patch -d "$tmp" -p1 --quiet < "$p"
    done
    mv "$tmp" "$src"
fi
# The capture shim replaces radeon_noop. Sources stay in the ReactOS tree.
cat > "$src/src/amd/drm-shim/meson.build" <<MESON
libradeon_noop_drm_shim = shared_library(
  'radeon_noop_drm_shim',
  ['$here/radeon_capture_drm_shim.c', '$here/capture_info.c', '$radeon/drm/rdrm_info.c'],
  include_directories: [inc_include, inc_src, inc_amd],
  dependencies: dep_drm_shim,
  gnu_symbol_visibility : 'hidden',
  install : false,
)
MESON
if [[ ! -f build/build.ninja ]]; then
    meson setup build "$src" --wrap-mode=nofallback --buildtype=debugoptimized \
        -Dplatforms= -Dgallium-drivers=r600 -Dvulkan-drivers= -Dllvm=disabled \
        -Degl=enabled -Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dglx=disabled \
        -Dgbm=disabled -Dglvnd=disabled -Dtools=drm-shim -Dbuild-tests=false \
        -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled \
        -Dlmsensors=disabled -Dvideo-codecs=
fi
ninja -C build -j "${JOBS:-8}"
cc -O1 -Wall -Werror -I"$src/include" "$here/scenes.c" -o scenes \
    -L build/src/egl -lEGL -lm

shim=$PWD/build/src/amd/drm-shim/libradeon_noop_drm_shim.so
for scene in "${scenes[@]}"; do
    rm -rf "capture/$scene"
    mkdir -p "capture/$scene"
    LD_LIBRARY_PATH=$PWD/build/src/egl:$PWD/build/src/gallium/targets/dri \
    LIBGL_DRIVERS_PATH=$PWD/build/src/gallium/targets/dri \
    LD_PRELOAD=$shim MESA_LOADER_DRIVER_OVERRIDE=r600 \
    RADEON_CAPTURE=$PWD/capture/$scene ./scenes "$scene"
    echo "$scene: $(ls "capture/$scene" | wc -l) command streams"
done
