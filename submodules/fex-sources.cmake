# SPDX-License-Identifier: GPL-2.0-or-later
# The MinGW front ends need only these seven of FEX's upstream gitlinks.
# Prefer installed source trees. Never initialize binary test submodules.
function(fex_component path name repo revision sha)
    if(IS_DIRECTORY "${root}/${path}")
        file(GLOB existing "${root}/${path}/*")
        if(existing)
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
    file(COPY "${src}/" DESTINATION "${stage}/${path}" PATTERN ".git" EXCLUDE)
endfunction()

function(prepare_fex)
    set(rev 3ae9a420ce0439c006ff274f7041eb07779d705a)
    if(FEX_SOURCE_DIR)
        set(root "${FEX_SOURCE_DIR}")
    else()
        find_path(FEX_INSTALLED_SOURCE Data/CMake/toolchain_mingw.cmake
            PATH_SUFFIXES src/fex share/fex NO_CMAKE_FIND_ROOT_PATH)
        if(FEX_INSTALLED_SOURCE)
            set(root "${FEX_INSTALLED_SOURCE}")
        else()
            port_fetch(root fex_ros "https://codeload.github.com/LiberNT/FEX/tar.gz/${rev}"
                8a42054726f1c6a298cda29ee86acb48492549cade3e99ff19e2b742d55e33ba)
        endif()
    endif()
    if(NOT EXISTS "${root}/Data/CMake/toolchain_mingw.cmake")
        message(FATAL_ERROR "Expected LiberNT/FEX ${rev} in ${root}")
    endif()
    set(stage "${CMAKE_BINARY_DIR}/fex-source")
    file(COPY "${root}/" DESTINATION "${stage}" PATTERN ".git" EXCLUDE)
    fex_component(External/fmt fmt fmtlib/fmt
        1be298e1bd68957e4cd352e1f676f00e07dcfb57 d041f836d9b2a3c1c0fe3cce81ffe6a4a257028faa2f4af0dd20d7e58b493766 src/format.cc)
    fex_component(External/range-v3 range-v3 ericniebler/range-v3
        ca1388fb9da8e69314dda222dc7b139ca84e092f 57a6fca5d60a85b84e8efecc62f0ca064e6b1f89b97b513284fe7f5bd43d49eb include/range/v3/all.hpp)
    fex_component(External/rpmalloc rpmalloc eotics-com/rpmalloc
        9bdc40f198c76cef6159b1b86d0a2af72f904605 3bc58293cd53cf965d97ef3dd40eb1e4ea545bdb8760e186ee6441281e38a733 rpmalloc/rpmalloc.c)
    fex_component(External/unordered_dense unordered_dense martinus/unordered_dense
        3234af2c03549bc85656bfd3a86993bf1cd8aef1 aa68d77ef88475db710bf647017f5ccb13ceec6f55f3defa37e995b043eb990b include/ankerl/unordered_dense.h)
    fex_component(External/xxhash xxhash Cyan4973/xxHash
        e626a72bc2321cd320e953a0ccf1584cad60f363 34e71c085636fbc1726482996d92719d0a16e6a6097970ecf2990a27b3821162 xxhash.c)
    fex_component(External/vixl vixl FEX-Emu/vixl
        5f418449c48f6ca3ad37c47ec632f17a561c0580 3190537598c3495442fe197f5e7b2adc5b75a744275752f700f6748813d43fc7 src/aarch64/assembler-aarch64.cc)
    fex_component(Source/Common/cpp-optparse cpp-optparse Sonicadvance1/cpp-optparse
        9f94388a339fcbb0bc95c17768eb786c85988f6e 68e6b500890270517d226abbc3610135de1600ddde29f44c9b68cca5e2a17f60 OptionParser.cpp)

    find_program(FEX_PATCH_TOOL patch REQUIRED)
    set(diff "${REACTOS_SOURCE_DIR}/submodules/fex-mingw.patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${diff}")
    # Accept both the pristine revision and previously prepared local trees.
    set(cmd "${FEX_PATCH_TOOL}" -s -f -F0 -p1 -i "${diff}")
    execute_process(COMMAND ${cmd} --dry-run -R WORKING_DIRECTORY "${stage}"
        OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE unpatched)
    if(unpatched)
        execute_process(COMMAND ${cmd} WORKING_DIRECTORY "${stage}" RESULT_VARIABLE status)
        if(status)
            message(FATAL_ERROR "Cannot apply FEX compatibility changes to ${root}")
        endif()
    endif()
    set(FEX_SOURCE_DIR "${stage}" PARENT_SCOPE)
    set(FEX_REVISION "${rev}" PARENT_SCOPE)
endfunction()
prepare_fex()
