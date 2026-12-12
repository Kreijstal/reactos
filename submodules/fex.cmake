# FEX has mutually exclusive Windows front ends. Both build from the same
# checkout using its LLVM-MinGW toolchain, independently of the NT kernel.
set(FEX_SOURCE_DIR "" CACHE PATH "LiberNT/FEX checkout with initialized dependencies")
set(FEX_BUILD_ROOT "${CMAKE_BINARY_DIR}/fex" CACHE PATH "Parent of the two FEX build directories")
set(FEX_BUILD_JOBS 2 CACHE STRING "Parallel jobs for each FEX compiler build")
if(NOT EXISTS "${FEX_SOURCE_DIR}/Data/CMake/toolchain_mingw.cmake")
    message(FATAL_ERROR "Set FEX_SOURCE_DIR to the prepared LiberNT/FEX checkout (docs/libernt-ports.md)")
endif()

function(add_fex_frontend name cpu)
    set(build "${FEX_BUILD_ROOT}/f-${cpu}")
    set(dll "${CMAKE_BINARY_DIR}/${name}.dll")
    add_custom_target(${name}
        COMMAND "${CMAKE_COMMAND}" -S "${FEX_SOURCE_DIR}" -B "${build}" -G Ninja
            "-DCMAKE_TOOLCHAIN_FILE=${FEX_SOURCE_DIR}/Data/CMake/toolchain_mingw.cmake"
            -DMINGW_TRIPLE=${cpu}-w64-mingw32 -DCMAKE_BUILD_TYPE=Release
            -DENABLE_LTO=OFF -DENABLE_ASSERTIONS=ON -DENABLE_X86_HOST_DEBUG=ON
            -DBUILD_TESTING=OFF -DTUNE_CPU=none -DCMAKE_CXX_SCAN_FOR_MODULES=OFF
            -DBUILD_THUNKS=OFF -DBUILD_FEXCONFIG=OFF -DINSTALL_CONFIG_FILES=OFF
            -DENABLE_ZYDIS=OFF -DENABLE_VIXL_SIMULATOR=OFF -DENABLE_VIXL_DISASSEMBLER=OFF
            -DENABLE_GDB_SYMBOLS=OFF -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF
        COMMAND "${CMAKE_COMMAND}" --build "${build}" --target ${name} --parallel ${FEX_BUILD_JOBS}
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${build}/Bin/lib${name}.dll" "${dll}"
        BYPRODUCTS "${dll}"
        VERBATIM)
    add_cd_file(TARGET ${name} FILE "${dll}" DESTINATION reactos/system32 FOR all)
endfunction()

add_fex_frontend(wow64fex aarch64)
add_fex_frontend(arm64ecfex arm64ec)
add_custom_target(fex DEPENDS wow64fex arm64ecfex)
