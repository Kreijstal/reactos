# SPDX-License-Identifier: GPL-2.0-or-later
# The MinGW front ends need only these seven of FEX's upstream gitlinks.
# Prefer installed source trees. Never initialize binary test submodules.
function(fex_component path name repo revision sha)
    if(IS_DIRECTORY "${root}/${path}")
        file(GLOB existing "${root}/${path}/*")
        if(existing)
            set(component_root "${root}/${path}" PARENT_SCOPE)
            return()
        endif()
    endif()
    find_path(FEX_${name}_SOURCE NAMES ${ARGN}
        PATH_SUFFIXES "src/${name}" "share/${name}" NO_CMAKE_FIND_ROOT_PATH)
    if(FEX_${name}_SOURCE)
        set(src "${FEX_${name}_SOURCE}")
    else()
        port_fetch(src fex_${name} "https://codeload.github.com/${repo}/tar.gz/${revision}" "${sha}")
    endif()
    set(component_root "${src}" PARENT_SCOPE)
    file(COPY "${src}/" DESTINATION "${stage}/${path}" PATTERN ".git" EXCLUDE)
endfunction()

function(prepare_fex)
    set(rev 9618b5adef54fb5c585d6aceb1f6a070d2faccf6)
    port_source(root fex Data/CMake/toolchain_mingw.cmake
        "${REACTOS_SOURCE_DIR}/submodules/fex-mingw"
        "https://codeload.github.com/FEX-Emu/FEX/tar.gz/${rev}"
        1237f7722772244dbdbd28207553c6537d6169ea8b830021e04bf751d7ecaa36)
    if(NOT EXISTS "${root}/Data/CMake/toolchain_mingw.cmake")
        message(FATAL_ERROR "Expected FEX-Emu/FEX ${rev} in ${root}")
    endif()
    set(stage "${CMAKE_BINARY_DIR}/fex-upstream-source")
    file(COPY "${root}/" DESTINATION "${stage}" PATTERN ".git" EXCLUDE)
    fex_component(External/fmt fmt fmtlib/fmt
        1be298e1bd68957e4cd352e1f676f00e07dcfb57 d041f836d9b2a3c1c0fe3cce81ffe6a4a257028faa2f4af0dd20d7e58b493766 src/format.cc)
    fex_component(External/range-v3 range-v3 ericniebler/range-v3
        ca1388fb9da8e69314dda222dc7b139ca84e092f 57a6fca5d60a85b84e8efecc62f0ca064e6b1f89b97b513284fe7f5bd43d49eb include/range/v3/all.hpp)
    fex_component(External/rpmalloc rpmalloc FEX-Emu/rpmalloc
        1d85c246cd827ead6865f4f880d4fef53f2b1864 201b7f48b1e0202967b816b833261d8aea2a4943e0da92c82107a54c0b89f62c rpmalloc/rpmalloc.c)
    port_patch("${component_root}" "${stage}/External/rpmalloc" "${REACTOS_SOURCE_DIR}/submodules/rpmalloc-windows")
    fex_component(External/unordered_dense unordered_dense martinus/unordered_dense
        3234af2c03549bc85656bfd3a86993bf1cd8aef1 aa68d77ef88475db710bf647017f5ccb13ceec6f55f3defa37e995b043eb990b include/ankerl/unordered_dense.h)
    fex_component(External/xxhash xxhash Cyan4973/xxHash
        e626a72bc2321cd320e953a0ccf1584cad60f363 34e71c085636fbc1726482996d92719d0a16e6a6097970ecf2990a27b3821162 xxhash.c)
    fex_component(External/vixl vixl FEX-Emu/vixl
        5f418449c48f6ca3ad37c47ec632f17a561c0580 3190537598c3495442fe197f5e7b2adc5b75a744275752f700f6748813d43fc7 src/aarch64/assembler-aarch64.cc)
    fex_component(Source/Common/cpp-optparse cpp-optparse Sonicadvance1/cpp-optparse
        9f94388a339fcbb0bc95c17768eb786c85988f6e 68e6b500890270517d226abbc3610135de1600ddde29f44c9b68cca5e2a17f60 OptionParser.cpp)

    port_patch("${root}" "${stage}" "${REACTOS_SOURCE_DIR}/submodules/fex-mingw")
    set(FEX_SOURCE_DIR "${stage}" PARENT_SCOPE)
    set(FEX_REVISION "${rev}" PARENT_SCOPE)
endfunction()
prepare_fex()
