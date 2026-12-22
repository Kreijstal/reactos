#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Cross-build a standalone Windows capture test, never a replacement ICD.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?pass a work directory outside the source tree}"
cd "$1"
archive=mesa-25.0.7.tar.xz
if [[ ! -f $archive ]]; then
    curl -fLSs --retry 3 "https://archive.mesa3d.org/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "592272df3cf01e85e7db300c449df5061092574d099da275d19e97ef0510f8a6  $archive" | sha256sum -c -

# Use a private tree. Only uname in the DRM renderer string requires a
# Unix header. Build the real R600 library without linking the DRM winsys.
src=aruba-mesa-25.0.7
if [[ ! -d $src ]]; then
    tmp=$(mktemp -d ./trace.XXXXXXXX)
    tar -xf "$archive" --strip-components=1 -C "$tmp"
    sed -i '/^#include <sys\/utsname.h>/d; /struct utsname uname_data;/d;
            /if (uname(\&uname_data) == 0)/,/uname_data.release);/d' \
        "$tmp/src/gallium/drivers/r600/r600_pipe_common.c"
    cat >> "$tmp/src/gallium/targets/wgl/meson.build" <<'MESON'

executable('aruba-trace', 'aruba_trace.c',
  include_directories: [inc_include, inc_src, inc_mesa, inc_gallium,
                        inc_gallium_aux, inc_gallium_drivers, inc_amd_common],
  link_with: [libr600, libgallium, libglsl, libmesa, libglapi_static, libglapi, libgalliumvl_stub],
  dependencies: [dep_ws2_32, idep_nir, idep_mesautil],
  install: false)
MESON
    mv "$tmp" "$src"
fi
cp "$here/aruba_trace.c" "$src/src/gallium/targets/wgl/"
meson setup --reconfigure trace-build "$src" --cross-file "$here/../../nouveau/mesa/mingw.ini" \
    --wrap-mode=nofallback --buildtype=release -Doptimization=1 \
    -Dplatforms=windows -Dgallium-drivers=softpipe,r600 -Dgallium-wgl-dll-name=rosmesa \
    -Dvulkan-drivers= -Dllvm=disabled -Dzlib=disabled -Dzstd=disabled \
    -Dexpat=disabled -Degl=disabled -Dglx=disabled -Dgles1=disabled \
    -Dgles2=disabled -Dgbm=disabled -Dbuild-tests=false
target=src/gallium/targets/wgl/aruba-trace.exe
ninja -C trace-build -j "${JOBS:-8}" "$target"
x86_64-w64-mingw32-strip --strip-unneeded -o aruba-trace.exe "trace-build/$target"
